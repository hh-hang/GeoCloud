"""Asset resolution shared by registered scenes and the example workbench."""
import json
import math
from pathlib import Path
from urllib.parse import urljoin, urlparse

def load_examples(path):
    entries = json.loads(path.read_text(encoding='utf-8'))
    datasets = (json.loads(path.with_name('datasets.json').read_text(encoding='utf-8'))
                if any('layers' in item for item in entries) else {})
    examples = {}
    for item in entries:
        example = dict(item)
        seen = set()
        kinds = set()
        scene_layers = []
        for layer in item.get('layers', []):
            layer_id = layer['id']
            source = datasets[layer['datasetId']]
            kind = source['kind']
            if layer_id in seen or kind in kinds:
                raise ValueError(f"Duplicate layer id or kind in example {item['id']}: {layer_id}")
            seen.add(layer_id)
            kinds.add(kind)
            scene_layers.append({**layer, 'kind': kind})
            if kind == 'terrain':
                example['terrainAssetId'] = source['assetId']
            elif kind == 'tileset':
                asset_id = source.get('assetId')
                location = source.get('path', source.get('url'))
                has_asset = type(asset_id) is int and asset_id > 0
                has_location = isinstance(location, str) and bool(location.strip())
                if has_asset == has_location:
                    raise ValueError(
                        f"Tileset dataset {layer['datasetId']} needs exactly one of path, url or assetId")
                if has_asset:
                    example['tilesetAssetId'] = asset_id
                else:
                    example[kind] = location.strip()
            elif kind in ('model', 'vector'):
                example[kind] = source['path']
        if 'layers' in item:
            example['layers'] = scene_layers
        examples[example['id']] = example
    return examples


def is_remote_tileset(source):
    url = urlparse(str(source))
    return url.scheme in ('http', 'https') and bool(url.hostname)


def tileset_height(document):
    extras = document.get('extras')
    if not isinstance(extras, dict) or 'heightOffsetAnchor' not in extras:
        return None
    offset = extras['heightOffsetM']
    lon, lat = extras['heightOffsetAnchor']
    if (not all(type(value) in (float, int) and math.isfinite(value)
                for value in (offset, lon, lat)) or abs(lon) > 180 or abs(lat) > 90):
        raise ValueError('expected a finite offset in metres and a valid longitude/latitude')
    lon, lat = math.radians(lon), math.radians(lat)
    return offset, [math.cos(lat) * math.cos(lon), math.cos(lat) * math.sin(lon), math.sin(lat)]


def tileset_content_uri(root, source_uri):
    content = root['content']
    uri = content.get('uri', content.get('url'))
    if not isinstance(uri, str) or not uri or root.get('children') or root.get('contents'):
        raise ValueError('expected one external tileset in root.content')
    return urljoin(source_uri, uri)


def runtime_tilesets(examples, content_root):
    layers = {}
    for example in examples.values():
        for layer in example.get('layers', []):
            if layer['kind'] != 'tileset' or layer.get('runtime') is not True:
                continue
            layer_id = layer['id']
            spec = dict(id=layer_id, datasetId=layer['datasetId'])
            try:
                asset_id = example.get('tilesetAssetId')
                if type(asset_id) is int and asset_id > 0:
                    spec['assetId'] = asset_id
                else:
                    spec['source'] = example['tileset']
                if 'assetId' not in spec and not is_remote_tileset(spec['source']):
                    manifest = (content_root / spec['source']).resolve()
                    if content_root not in manifest.parents:
                        raise ValueError('tileset is outside the content root')
                    spec['source'] = manifest.as_uri()
                    document = json.loads(manifest.read_text(encoding='utf-8-sig'))
                    height = tileset_height(document)
                    if height:
                        offset, up = height
                        if abs(offset) > 100000:
                            raise ValueError('height offset exceeds the supported range')
                        spec.update(heightOffsetM=offset, up=up)
                        # Pure offset wrappers delegate the root load to their registered source.
                        # Any existing root transform remains part of the original manifest.
                        root = document['root']
                        if 'transform' not in root:
                            spec['source'] = tileset_content_uri(root, spec['source'])
            except (AttributeError, KeyError, OSError, TypeError, ValueError, OverflowError):
                spec['error'] = 'tileset-config-invalid'
            existing = layers.setdefault(layer_id, spec)
            if existing != spec:
                raise ValueError(f'Conflicting runtime tileset id: {layer_id}')
            if 'heightOffsetM' in spec:
                layer['heightOffsetM'] = spec['heightOffsetM']
    return list(layers.values())


def prepare_tileset(source, work):
    """Resolve an optional height offset on a local external-tileset wrapper."""
    if not isinstance(source, Path):
        return source

    try:
        document = json.loads(source.read_text(encoding='utf-8-sig'))
        height = tileset_height(document)
        if height is None:
            return source
        offset, up = height

        root = document['root']
        content = root['content']
        uri = tileset_content_uri(root, source.resolve().as_uri())
        # Preserve the source URI base when saving the manifest in the worker directory.
        content.pop('url', None)
        content['uri'] = uri

        transform = root.get('transform', [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1])
        if (not isinstance(transform, list) or len(transform) != 16 or
                not all(type(value) in (float, int) and math.isfinite(value) for value in transform) or
                transform[3::4] != [0, 0, 0, 1]):
            raise ValueError('expected an affine 4x4 transform')
        for axis, component in enumerate(up):
            transform[12 + axis] += offset * component
        root['transform'] = transform

        destination = work / 'tileset-height-offset.json'
        temporary = destination.with_suffix('.tmp')
        temporary.write_text(json.dumps(document, allow_nan=False), encoding='utf-8')
        temporary.replace(destination)
        return destination
    except (AttributeError, KeyError, TypeError, ValueError, OverflowError, OSError) as error:
        raise OSError(f'Could not prepare tileset {source}: {error}') from error

