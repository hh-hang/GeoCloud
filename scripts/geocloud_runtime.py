"""Session-owned resources; network assets use administrator-approved origins."""
import copy
import json
import os
import shutil
import threading
import time
import uuid
from pathlib import Path
from urllib.parse import urlparse
from urllib.request import HTTPRedirectHandler, build_opener
from geocloud_catalog import CatalogNotFound, identifier


class AssetOrigins:
    def __init__(self, origins=()):
        self.origins = {self.origin(value, declaration=True) for value in origins}

    @staticmethod
    def origin(value, declaration=False):
        if not isinstance(value, str) or "\\" in value:
            raise ValueError("Asset URL must be HTTP(S)")
        parsed = urlparse(value)
        if (parsed.scheme not in ("http", "https") or not parsed.hostname or
                parsed.username or parsed.password or "%" in parsed.hostname):
            raise ValueError("Asset URL must be HTTP(S) without embedded credentials")
        if declaration and (parsed.path not in ("", "/") or parsed.query or parsed.fragment):
            raise ValueError("Asset origin must not contain a path or query")
        return parsed.scheme, parsed.hostname.lower(), parsed.port or (443 if parsed.scheme == "https" else 80)

    def check(self, value):
        if self.origin(value) not in self.origins:
            raise PermissionError("Asset origin is not enabled; configure AllowedAssetOrigin on the server")
        return value

    def opener(self):
        policy = self
        class CheckedRedirect(HTTPRedirectHandler):
            def redirect_request(self, request, fp, code, message, headers, newurl):
                policy.check(newurl)
                return super().redirect_request(request, fp, code, message, headers, newurl)
        return build_opener(CheckedRedirect())


class SessionResources:
    MAX_BYTES = 512 * 1024 * 1024
    MAX_VECTOR_BYTES = 16 * 1024 * 1024
    MAX_MODEL_BYTES = 64 * 1024 * 1024
    MAX_RECORDS = 64

    def __init__(self, catalog, root, origins=()):
        self.catalog = catalog
        self.owner_root = Path(root).absolute().parent.resolve()
        self.root = Path(root).resolve()
        if self.root == self.owner_root or not self.root.is_relative_to(self.owner_root):
            raise ValueError("Session directory must stay inside its work directory")
        self.path = self.root / "native.json"
        self.root.mkdir(parents=True, exist_ok=True)
        self.policy = AssetOrigins(origins)
        self.lock = threading.RLock()
        self.closed = threading.Event()
        self.cleaned = threading.Event()
        self.records = {}
        self._write()

    def _check(self):
        if self.closed.is_set():
            raise PermissionError("Session has ended")

    def _delete(self, folder):
        folder = Path(folder)
        if not folder.resolve().is_relative_to(self.root):
            raise ValueError("Resource directory is outside this session")
        if folder.is_dir():
            shutil.rmtree(folder)

    def _write(self):
        self._check()
        datasets, scenes = {}, {}
        native_extra = {"vectors": {}, "models": {}}
        for record in self.records.values():
            datasets.update(record["datasets"])
            scenes.update(record["scenes"])
            if "vectors" in record:
                native_extra["vectors"].update(record["vectors"])
            if "models" in record:
                native_extra["models"].update(record["models"])
        compiler = copy.copy(self.catalog)
        compiler.path = self.path
        compiled = compiler._native(datasets, scenes)
        compiled["vectors"].update(native_extra["vectors"])
        compiled.setdefault("models", {}).update(native_extra["models"])
        document = {"native": compiled}
        temporary = self.path.with_suffix(".tmp")
        temporary.write_text(json.dumps(document, ensure_ascii=False, allow_nan=False), encoding="utf-8")
        for attempt in range(20):
            try:
                self._check()
                os.replace(temporary, self.path)
                return
            except PermissionError:
                self._check()
                if attempt == 19:
                    raise
                time.sleep(0.01)

    def _source(self, kind, source, source_id):
        allowed = {"path", "url", "assetId"} if kind == "tileset" else ({"path"} if kind == "vector" else {"url", "assetId", "credit"})
        if not isinstance(source, dict) or set(source) - allowed:
            raise ValueError("Unsupported resource source fields")
        if "url" in source:
            self.policy.check(source["url"])
        return self.catalog._dataset(
            {"id": source_id, "kind": kind, **source},
            allow_http=True)

    def create(self, kind, options):
        with self.lock:
            self._check()
            if not isinstance(options, dict):
                raise ValueError("Resource options must be an object")
            if len(self.records) >= self.MAX_RECORDS:
                raise ValueError("Too many session resources; remove unused resources first")
            resource_id = "runtime-" + uuid.uuid4().hex
            folder = self.root / resource_id
            datasets, scenes = {}, {}
            try:
                if kind == "globe":
                    if set(options) - {"baseLayer", "terrain"}:
                        raise ValueError("Globe options support baseLayer and terrain")
                    layers = []
                    for key, dataset_kind, default_asset in (("baseLayer", "imagery", 2), ("terrain", "terrain", 1)):
                        source = options.get(key, False)
                        if source is False:
                            continue
                        if source is True:
                            source = {"assetId": default_asset}
                        dataset_id = resource_id + "-" + key.lower()
                        datasets[dataset_id] = self._source(dataset_kind, source, dataset_id)
                        layers.append({"id": key, "datasetId": dataset_id})
                    scenes[resource_id] = self.catalog._scene(
                        {"id": resource_id, "mode": "globe", "layers": layers}, datasets)
                    self.records[resource_id] = {"kind": kind, "datasets": datasets, "scenes": scenes}
                elif kind in ("tileset", "imagery", "terrain"):
                    datasets[resource_id] = self._source(kind, options, resource_id)
                    self.records[resource_id] = {"kind": kind, "datasets": datasets, "scenes": scenes}
                elif kind == "vector":
                    if set(options) - {"path", "url", "data"} or len(options) != 1:
                        raise ValueError("Vector options require exactly one of path, url or data")
                    if "path" in options:
                        datasets[resource_id] = self._source("vector", options, resource_id)
                        self.records[resource_id] = {"kind": kind, "datasets": datasets, "scenes": scenes}
                    else:
                        folder.mkdir(parents=True, exist_ok=True)
                        target = folder / "data.geojson"
                        if "url" in options:
                            checked = self.policy.check(options["url"])
                            with self.policy.opener().open(checked, timeout=15) as resp:
                                raw_bytes = resp.read(self.MAX_VECTOR_BYTES + 1)
                            if len(raw_bytes) > self.MAX_VECTOR_BYTES:
                                raise ValueError("Vector asset exceeds maximum size")
                            parsed = json.loads(raw_bytes.decode("utf-8-sig"))
                        else:
                            payload = options["data"]
                            parsed = json.loads(payload) if isinstance(payload, str) else payload
                        if not isinstance(parsed, dict) or not isinstance(parsed.get("type"), str):
                            raise ValueError("Vector payload must be a valid GeoJSON object")
                        serialized = json.dumps(parsed, ensure_ascii=False, allow_nan=False)
                        if len(serialized.encode("utf-8")) > self.MAX_VECTOR_BYTES:
                            raise ValueError("Vector payload exceeds maximum size")
                        target.write_text(serialized, encoding="utf-8")
                        self.records[resource_id] = {
                            "kind": kind,
                            "datasets": {},
                            "scenes": {},
                            "vectors": {
                                resource_id: {"id": resource_id, "datasetId": resource_id, "path": str(target)},
                            },
                        }
                elif kind == "model":
                    if set(options) - {"path", "url"} or len(options) != 1:
                        raise ValueError("Model options require exactly one of path or url")
                    if "path" in options:
                        relative = self.catalog._local_path(options["path"])
                        absolute = (self.catalog.content_root / relative).resolve()
                        if absolute.suffix.lower() not in {".glb", ".gltf"}:
                            raise ValueError("Models use a .glb or .gltf file")
                        stored = str(absolute)
                    else:
                        folder.mkdir(parents=True, exist_ok=True)
                        checked = self.policy.check(options["url"])
                        with self.policy.opener().open(checked, timeout=30) as resp:
                            raw_bytes = resp.read(self.MAX_MODEL_BYTES + 1)
                        if len(raw_bytes) > self.MAX_MODEL_BYTES:
                            raise ValueError("Model asset exceeds maximum size")
                        payload = raw_bytes.lstrip()
                        if payload.startswith(b"glTF"):
                            suffix = ".glb"
                        elif payload.startswith(b"{"):
                            suffix = ".gltf"
                        else:
                            raise ValueError("Model payload is not a glTF asset")
                        target = folder / ("model" + suffix)
                        target.write_bytes(raw_bytes)
                        stored = str(target.resolve())
                    self.records[resource_id] = {
                        "kind": kind,
                        "datasets": {},
                        "scenes": {},
                        "models": {
                            resource_id: {"id": resource_id, "datasetId": resource_id, "path": stored},
                        },
                    }
                else:
                    raise ValueError("Unsupported session resource type")
                try:
                    self._write()
                except Exception:
                    self.records.pop(resource_id, None)
                    raise
                return {"id": resource_id, "kind": kind}
            except Exception:
                self._delete(folder)
                raise

    def remove(self, resource_id):
        identifier(resource_id)
        with self.lock:
            self._check()
            record = self.records.pop(resource_id, None)
            if record is None:
                raise CatalogNotFound("Unknown session resource")
            try:
                self._write()
            except Exception:
                self.records[resource_id] = record
                raise
            self._delete(self.root / resource_id)

    def close(self, wait=False):
        self.closed.set()
        def cleanup():
            with self.lock:
                try:
                    self._delete(self.root)
                    self.records.clear()
                finally:
                    self.cleaned.set()
        threading.Thread(target=cleanup, daemon=True).start()
        if wait:
            self.cleaned.wait()
