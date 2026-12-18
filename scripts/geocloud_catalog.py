"""Persistent datasets and scenes used by HTTP clients and the native renderer."""
import copy
import hashlib
import json
import os
import re
import threading
import time
from pathlib import Path
from urllib.parse import urlparse

from geocloud_assets import prepare_tileset, runtime_tilesets


class CatalogConflict(RuntimeError):
    pass


class CatalogNotFound(LookupError):
    pass


KINDS = {"imagery", "terrain", "tileset", "vector"}
EMPTY_SCENE = {"id": "empty", "name": "空场景", "mode": "empty", "layers": [], "revision": 1}


def identifier(value):
    if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,79}", value):
        raise ValueError("id must contain 1..80 letters, digits, dots, underscores or hyphens")
    return value


class Catalog:
    def __init__(self, path, content_root, seed_datasets=None, seed_scenes=None):
        self.path = Path(path).resolve()
        self.content_root = Path(content_root).resolve()
        self.lock = threading.RLock()
        self.path.parent.mkdir(parents=True, exist_ok=True)
        if self.path.is_file():
            document = json.loads(self.path.read_text(encoding="utf-8-sig"))
            if (not isinstance(document, dict) or type(document.get("schemaVersion")) is not int or
                    document["schemaVersion"] != 1):
                raise ValueError("Catalog schemaVersion must be 1")
            dataset_items, scene_items = document.get("datasets", []), document.get("scenes", [])
            if not isinstance(dataset_items, list) or not isinstance(scene_items, list):
                raise ValueError("Catalog datasets and scenes must be arrays")
        else:
            dataset_items, scene_items = seed_datasets or [], seed_scenes or []
        self.datasets = {}
        for item in dataset_items:
            record = self._dataset(item)
            if record["id"] in self.datasets:
                raise ValueError("Duplicate dataset id")
            self.datasets[record["id"]] = record
        self.scenes = {"empty": copy.deepcopy(EMPTY_SCENE)}
        for item in scene_items:
            if item.get("id") == "empty":
                continue
            record = self._scene(item, self.datasets)
            if record["id"] in self.scenes:
                raise ValueError("Duplicate scene id")
            self.scenes[record["id"]] = record
        if self.path.is_file() and seed_scenes:
            # Refresh unmodified bundled example scenes (revision == 1) when examples/config/scenes.json changes.
            for item in seed_scenes:
                sid = item.get("id")
                existing = self.scenes.get(sid)
                if existing is not None and existing.get("revision") == 1:
                    self.scenes[sid] = self._scene(item, self.datasets)
        self._persist(self.datasets, self.scenes)

    @staticmethod
    def _fields(item, allowed):
        if not isinstance(item, dict):
            raise ValueError("Expected a JSON object")
        unknown = set(item) - set(allowed)
        if unknown:
            raise ValueError("Unknown fields: " + ", ".join(sorted(unknown)))
        revision = item.get("revision", 1)
        if type(revision) is not int or revision < 1:
            raise ValueError("revision must be a positive integer")

    def _local_path(self, value):
        if not isinstance(value, str) or not value or "\0" in value:
            raise ValueError("A dataset path is required")
        path = (self.content_root / value).resolve()
        if not path.is_relative_to(self.content_root) or not path.is_file():
            raise ValueError("Dataset must be an existing file inside ContentRoot")
        return path.relative_to(self.content_root).as_posix()

    @staticmethod
    def _remote_url(value, allow_http=False):
        if not isinstance(value, str):
            raise ValueError("url must be an HTTPS URL")
        url = urlparse(value)
        if url.scheme not in (("http", "https") if allow_http else ("https",)) or not url.hostname or url.username or url.password:
            raise ValueError("Use an allowed HTTP(S) URL and service-side credentials")
        if any(key in url.query.lower() for key in ("token=", "key=", "secret=", "signature=")):
            raise ValueError("Keep credentials in the server environment")
        return value

    def _dataset(self, item, allow_http=False):
        self._fields(item, {"id", "kind", "name", "path", "url", "assetId", "credit", "revision"})
        record = copy.deepcopy(item)
        identifier(record.get("id"))
        kind = record.get("kind")
        if not isinstance(kind, str) or kind not in KINDS:
            raise ValueError("Unsupported dataset kind")
        sources = [key for key in ("path", "url", "assetId") if key in record]
        if len(sources) != 1:
            raise ValueError("Supply exactly one of path, url or assetId")
        source = sources[0]
        if kind == "vector" and source != "path":
            raise ValueError("Vectors use a registered local path")
        if kind in ("imagery", "terrain") and source == "path":
            raise ValueError("Online imagery and terrain use url or assetId")
        if kind == "vector" and source == "assetId":
            raise ValueError("assetId is supported for imagery, terrain and tileset")
        if source == "path":
            record["path"] = self._local_path(record["path"])
            suffix = Path(record["path"]).suffix.lower()
            supported = {"tileset": {".json"},
                         "vector": {".json", ".geojson", ".gpkg", ".shp"}}
            if suffix not in supported[kind]:
                raise ValueError("Unsupported dataset file extension")
        elif source == "url":
            record["url"] = self._remote_url(record["url"], allow_http)
        elif type(record["assetId"]) is not int or record["assetId"] < 1:
            raise ValueError("assetId must be a positive integer")
        for field in ("name", "credit"):
            if field in record and not isinstance(record[field], str):
                raise ValueError(field + " must be a string")
        record["revision"] = record.get("revision", 1)
        return record

    def _scene(self, item, datasets):
        self._fields(item, {"id", "name", "mode", "camera", "clock", "layers", "globeShow", "revision"})
        record = copy.deepcopy(item)
        identifier(record.get("id"))
        if record["id"] == "empty":
            raise CatalogConflict("The empty scene is reserved")
        if record.get("mode") != "globe":
            raise ValueError("Scene mode must be globe")
        if "globeShow" in record and type(record["globeShow"]) is not bool:
            raise ValueError("globeShow must be a boolean")
        if "name" in record and not isinstance(record["name"], str):
            raise ValueError("name must be a string")
        if "clock" in record:
            from datetime import datetime
            clock = record["clock"]
            if not isinstance(clock, str) or not clock.strip():
                raise ValueError("clock must be an ISO-8601 timestamp string")
            try:
                datetime.fromisoformat(clock.replace("Z", "+00:00"))
            except ValueError as error:
                raise ValueError("clock must be a valid ISO-8601 timestamp") from error
        layers = record.setdefault("layers", [])
        if not isinstance(layers, list) or len(layers) > 32:
            raise ValueError("A scene supports at most 32 layers")
        ids, terrain = set(), 0
        for layer in layers:
            self._fields(layer, {"id", "datasetId", "runtime"})
            layer_id = identifier(layer.get("id"))
            dataset = datasets.get(identifier(layer.get("datasetId")))
            if dataset is None:
                raise ValueError("Unknown dataset reference")
            kind = dataset["kind"]
            if layer_id in ids:
                raise ValueError("Duplicate layer id")
            if kind == "terrain":
                terrain += 1
                if terrain > 1:
                    raise ValueError("A scene supports one terrain source")
            ids.add(layer_id)
            if "runtime" in layer and (type(layer["runtime"]) is not bool or kind != "tileset"):
                raise ValueError("runtime is a boolean supported for 3D Tiles")
            if kind == "tileset" and "runtime" not in layer:
                layer["runtime"] = False
        camera = record.get("camera")
        if camera is not None:
            import math
            required_keys = {"lon", "lat", "rangeM"}
            allowed_keys = required_keys | {"heightM", "headingDeg", "pitchDeg"}
            if not isinstance(camera, dict) or not required_keys.issubset(camera) or not set(camera).issubset(allowed_keys):
                raise ValueError("camera requires lon, lat and rangeM (optional heightM, headingDeg, pitchDeg)")
            if not all(type(value) in (int, float) and math.isfinite(value) for value in camera.values()):
                raise ValueError("camera values must be finite")
            if abs(camera["lon"]) > 180 or abs(camera["lat"]) > 90 or not 0 < camera["rangeM"] <= 1e9:
                raise ValueError("camera is outside supported bounds")
            if "heightM" in camera and abs(camera["heightM"]) > 1e7:
                raise ValueError("camera heightM is outside supported bounds")
            if "pitchDeg" in camera and not -90 <= camera["pitchDeg"] <= 90:
                raise ValueError("camera pitchDeg must be within [-90, 90]")
        record["revision"] = record.get("revision", 1)
        return record

    def _native(self, datasets, scenes):
        # Use the existing local 3D Tiles wrapper/height-offset implementation.
        tiles = {}
        vectors = {}
        imagery = {}
        terrain = {}
        for dataset in datasets.values():
            kind = dataset["kind"]
            if kind == "vector":
                vectors[dataset["id"]] = {
                    "id": dataset["id"],
                    "datasetId": dataset["id"],
                    "path": str(self.content_root / dataset["path"]),
                }
                continue
            if kind == "imagery":
                entry = {"id": dataset["id"], "datasetId": dataset["id"], "credit": dataset.get("credit", "")}
                if "assetId" in dataset:
                    entry["assetId"] = dataset["assetId"]
                else:
                    entry["url"] = dataset["url"]
                imagery[dataset["id"]] = entry
                continue
            if kind == "terrain":
                entry = {"id": dataset["id"], "datasetId": dataset["id"]}
                if "assetId" in dataset:
                    entry["assetId"] = dataset["assetId"]
                else:
                    entry["url"] = dataset["url"]
                terrain[dataset["id"]] = entry
                continue
            if kind != "tileset":
                continue
            if "assetId" in dataset:
                tiles[dataset["id"]] = {
                    "id": dataset["id"],
                    "datasetId": dataset["id"],
                    "assetId": dataset["assetId"],
                }
                continue
            source = dataset.get("path", dataset.get("url"))
            example = {"tileset": source, "layers": [
                {"id": dataset["id"], "datasetId": dataset["id"], "kind": "tileset", "runtime": True}]}
            spec = runtime_tilesets({"registered": example}, self.content_root)[0]
            tiles[dataset["id"]] = spec
        native = {"empty": {"mode": "empty", "revision": "1", "runtimeTilesets": list(tiles.values())}}
        for scene in scenes.values():
            if scene["id"] == "empty":
                continue
            preset = {"mode": scene["mode"], "terrainAssetId": 0}
            if scene.get("globeShow") is False:
                preset["globeShow"] = False
            sources = []
            layer_tiles = dict(tiles)
            imagery_layers = []
            vector_layers = []
            active_tilesets = []
            fused_tilesets = []
            for layer in scene["layers"]:
                dataset = datasets[layer["datasetId"]]
                kind = dataset["kind"]
                sources.append(dataset)
                if kind == "vector":
                    vector_layers.append({
                        "id": layer["id"],
                        "datasetId": dataset["id"],
                        "path": str(self.content_root / dataset["path"]),
                    })
                elif kind == "terrain":
                    if "assetId" in dataset:
                        preset["terrainAssetId"] = dataset["assetId"]
                    else:
                        preset["terrainUrl"] = dataset["url"]
                elif kind == "imagery":
                    entry = {"id": layer["id"], "credit": dataset.get("credit", "")}
                    if "assetId" in dataset:
                        entry["assetId"] = dataset["assetId"]
                    else:
                        entry["url"] = dataset["url"]
                    imagery_layers.append(entry)
                elif layer["runtime"]:
                    layer_tiles[layer["id"]] = {**tiles[dataset["id"]], "id": layer["id"]}
                    active_tilesets.append(layer["id"])
                else:
                    fused_tilesets.append((layer, dataset))
            if len(fused_tilesets) == 1 and not active_tilesets:
                layer, dataset = fused_tilesets[0]
                if "assetId" in dataset:
                    preset["tilesetAssetId"] = dataset["assetId"]
                else:
                    source = dataset.get("path", dataset.get("url"))
                    if "path" in dataset:
                        folder = self.path.parent / "prepared" / dataset["id"]
                        folder.mkdir(parents=True, exist_ok=True)
                        source = str(prepare_tileset(self.content_root / source, folder))
                    preset["tileset"] = source
            else:
                for layer, dataset in fused_tilesets:
                    layer_tiles[layer["id"]] = {**tiles[dataset["id"]], "id": layer["id"]}
                    active_tilesets.append(layer["id"])
            if imagery_layers:
                first = imagery_layers[0]
                if "assetId" in first:
                    preset["imageryAssetId"] = first["assetId"]
                else:
                    preset["imageryUrl"] = first["url"]
                preset["imageryCredit"] = first["credit"]
                preset["imageryLayers"] = imagery_layers
            if vector_layers:
                preset.update(vector=vector_layers[0]["path"], vectorId=vector_layers[0]["id"],
                              vectorDatasetId=vector_layers[0]["datasetId"], vectorLayers=vector_layers)
            if active_tilesets:
                preset["activeTilesets"] = active_tilesets
            preset["runtimeTilesets"] = list(layer_tiles.values())
            preset["revision"] = hashlib.sha256(json.dumps(
                [scene, sources], sort_keys=True, allow_nan=False).encode()).hexdigest()
            native[scene["id"]] = preset
        return {"scenes": native, "tilesets": tiles, "vectors": vectors, "imagery": imagery, "terrain": terrain}

    def _persist(self, datasets, scenes):
        document = {"schemaVersion": 1, "datasets": list(datasets.values()),
                    "scenes": list(scenes.values()), "native": self._native(datasets, scenes)}
        temporary = self.path.with_suffix(self.path.suffix + ".tmp")
        temporary.write_text(json.dumps(document, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf-8")
        for attempt in range(20):
            try:
                os.replace(temporary, self.path)
                return
            except PermissionError:
                if attempt == 19:
                    raise
                time.sleep(0.01)

    def list(self, collection):
        with self.lock:
            return [copy.deepcopy(record) for record in getattr(self, collection).values()]

    def get(self, collection, record_id):
        identifier(record_id)
        with self.lock:
            record = getattr(self, collection).get(record_id)
            if record is None:
                raise CatalogNotFound("Unknown " + collection + " id")
            return copy.deepcopy(record)

    def put(self, collection, item, update=False):
        with self.lock:
            record = self._dataset(item) if collection == "datasets" else self._scene(item, self.datasets)
            table = getattr(self, collection)
            previous = table.get(record["id"])
            if update:
                if previous is None:
                    raise CatalogNotFound("Record does not exist")
                if item.get("revision") != previous["revision"]:
                    raise CatalogConflict("Stale revision; reload the record before saving")
                record["revision"] = previous["revision"] + 1
            elif previous:
                record["revision"] = previous["revision"]
                if record == previous:
                    return copy.deepcopy(previous), False
                raise CatalogConflict("The id is already registered")
            datasets, scenes = dict(self.datasets), dict(self.scenes)
            (datasets if collection == "datasets" else scenes)[record["id"]] = record
            if collection == "datasets":
                for scene in scenes.values():
                    if scene["id"] != "empty":
                        self._scene(scene, datasets)
            self._persist(datasets, scenes)
            self.datasets, self.scenes = datasets, scenes
            return copy.deepcopy(record), not update

    def delete(self, collection, record_id, revision):
        if type(revision) is not int or revision < 1:
            raise ValueError("revision must be a positive integer")
        with self.lock:
            record = self.get(collection, record_id)
            if collection == "scenes" and record_id == "empty":
                raise CatalogConflict("The empty scene is reserved")
            if revision != record["revision"]:
                raise CatalogConflict("Stale revision; reload the record before deleting")
            if collection == "datasets" and any(
                    layer["datasetId"] == record_id for scene in self.scenes.values() for layer in scene["layers"]):
                raise CatalogConflict("Dataset is referenced by a scene")
            datasets, scenes = dict(self.datasets), dict(self.scenes)
            del (datasets if collection == "datasets" else scenes)[record_id]
            self._persist(datasets, scenes)
            self.datasets, self.scenes = datasets, scenes
