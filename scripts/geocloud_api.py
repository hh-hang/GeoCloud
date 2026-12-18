"""Browser-facing API for catalog records and rendering sessions."""
from urllib.parse import unquote
from geocloud_catalog import identifier

API_PREFIX = "/api"


def capabilities():
    return {
        "protocolVersion": 1,
        "singleVkDevice": True, "sharedSceneResources": True,
        "globeTerrainImagery": True, "tilesetFuse": True, "vectorOverlay": True,
        "liveTilesSoftLimit": True, "tileSoftLimit": 64,
        "cppSdk": True, "jsSdk": True, "restApi": True,
        "sceneCatalog": True, "sceneManagerPersist": False, "runtimeSceneLoading": True,
        "sessionResources": True, "directModelLoading": False, "directTilesetLoading": True,
        "entityCollection": False, "renderEffectsControl": False, "pluginRegistry": False,
        "platforms": ["windows-x64"], "gpuVendor": "nvidia",
        "sessionCapacityLimit": 2, "dynamicTilesetsPerSession": 8,
        "publicDeploy": False,
    }


def catalog_path(path):
    prefix = API_PREFIX + "/"
    if not path.startswith(prefix):
        return None
    parts = path[len(prefix):].split("/")
    if parts[0] not in ("datasets", "scenes") or len(parts) > 2:
        return None
    return parts[0], identifier(unquote(parts[1])) if len(parts) == 2 else None


def route_get(path, worker):
    if path == "/api/engine/capabilities":
        caps = capabilities()
        caps["vectorImport"] = True
        return 200, caps
    if path in ("/api/engine/status", "/api/performance", "/api/status"):
        return 200, worker.public_state()
    if path == "/api/network":
        return 200, {
            "protocolVersion": 1, "runtimeResources": worker.scene_sharing == "independent",
            "iceServers": [], "iceTransportPolicy": "all", "maximum": worker.stream_profile,
            "codecMode": worker.codec, "sceneMode": worker.scene_mode,
            "sceneSharing": worker.scene_sharing, "turnConfigured": worker.turn.enabled,
        }
    if path == "/api/examples":
        return 200, worker.example_state()
    if path == "/api/models":
        return 200, {"models": []}
    if path == "/api/openapi.json":
        return 200, openapi_document()
    if path == "/api/vector-import/crs/presets":
        return 200, worker.vector_import_presets()
    if path == "/api/vector-import/formats":
        return 200, worker.vector_import_formats()
    record_path = catalog_path(path)
    if record_path:
        catalog = worker.catalog
        if catalog is None:
            return 503, {"error": "Catalog is unavailable"}
        collection, record_id = record_path
        if record_id:
            return 200, {collection[:-1]: catalog.get(collection, record_id)}
        return 200, {collection: catalog.list(collection)}
    return None


def route_post(path, body, worker, *, method="POST"):
    record_path = catalog_path(path)
    if record_path:
        catalog = worker.catalog
        if catalog is None:
            return 503, {"error": "Catalog is unavailable"}
        collection, record_id = record_path
        if method == "DELETE" and record_id:
            catalog.delete(collection, record_id, body.get("revision"))
            return 200, {"deleted": record_id}
        if (method == "POST" and record_id is None) or (method == "PUT" and record_id):
            if record_id and body.get("id") != record_id:
                raise ValueError("Record id must match the URL")
            record, created = catalog.put(collection, body, update=method == "PUT")
            return 201 if created else 200, {collection[:-1]: record}
        return 405, {"error": "Unsupported method for this catalog route"}
    if method != "POST":
        return 405, {"error": "This endpoint requires POST"}
    if path in ("/api/sessions", "/api/session"):
        if path == "/api/session":
            return 202, worker.attach(body.get("profile"), body.get("wsPort"), body.get("initialScene"))
        profile = body.get("profile", worker.stream_profile)
        if profile not in ("720p30", "720p60", "1080p30", "1080p60"):
            raise ValueError("Unsupported video profile")
        slot = worker.attach(profile, body.get("wsPort"), body.get("initialScene"))
        return 202, {"protocolVersion": 1, **slot}
    if path in ("/api/sessions/status", "/api/session/status"):
        return 200, worker.status(body)
    if path in ("/api/sessions/stop", "/api/session/stop"):
        return 200, worker.stop_session(body.get("sessionId"), body.get("token"))
    if path in ("/api/sessions/resources", "/api/sessions/resources/remove"):
        return 200, worker.runtime_resource(body, remove=path.endswith("/remove"))
    if path == "/api/examples/run":
        return 200, worker.run_example(body.get("exampleId"), body.get("sessionId"), body.get("token"))
    if path == "/api/scene/job":
        return 202, worker.submit_scene(body)
    if path == "/api/browser-stats":
        return 202, worker.record_browser_stats(body)
    if path in ("/api/layers", "/api/entities", "/api/spatial/query"):
        return 501, {"error": "Unsupported",
                     "detail": "Use the connected Viewer for supported camera, layer and pick operations"}
    return None


def openapi_document():
    properties = {
        "id": {"type": "string", "pattern": "^[A-Za-z0-9][A-Za-z0-9._-]{0,79}$"},
        "revision": {"type": "integer", "minimum": 1},
    }
    schemas = {
        "Dataset": {"type": "object", "required": ["id", "kind"],
                    "properties": {**properties,
                        "kind": {"enum": ["tileset", "terrain", "imagery", "vector"]},
                        "path": {"type": "string"}, "url": {"type": "string"},
                        "assetId": {"type": "integer", "minimum": 1},
                        "name": {"type": "string"}, "credit": {"type": "string"}}},
        "Scene": {"type": "object", "required": ["id", "mode"],
                  "properties": {**properties,
                      "name": {"type": "string"}, "mode": {"enum": ["globe"]},
                      "camera": {"type": "object", "required": ["lon", "lat", "rangeM"],
                                 "properties": {"lon": {"type": "number"}, "lat": {"type": "number"},
                                                "rangeM": {"type": "number", "exclusiveMinimum": 0},
                                                "heightM": {"type": "number"},
                                                "headingDeg": {"type": "number"},
                                                "pitchDeg": {"type": "number"}}},
                      "clock": {"type": "string"},
                      "layers": {"type": "array", "items": {"type": "object", "required": ["id", "datasetId"],
                                 "properties": {"id": {"type": "string"}, "datasetId": {"type": "string"},
                                                "runtime": {"type": "boolean"}}}}}},
    }
    def operation(summary, response_code="200", schema=None):
        result = {"summary": summary, "responses": {
            response_code: {"description": "Successful operation"},
            "400": {"description": "Invalid input"}, "404": {"description": "Unknown record"},
            "409": {"description": "Version conflict or no available session"},
        }}
        if schema:
            result["requestBody"] = {"required": True, "content": {"application/json": {"schema": schema}}}
        return result
    paths = {}
    for resource, schema in (("datasets", "Dataset"), ("scenes", "Scene")):
        ref = {"$ref": "#/components/schemas/" + schema}
        paths[API_PREFIX + "/" + resource] = {
            "get": operation("List registered " + resource),
            "post": operation("Register " + schema.lower(), "201", ref)}
        paths[API_PREFIX + "/" + resource + "/{id}"] = {
            "parameters": [{"name": "id", "in": "path", "required": True, "schema": {"type": "string"}}],
            "get": operation("Read " + schema.lower()),
            "put": operation("Save " + schema.lower() + " with its observed revision", schema=ref),
            "delete": operation("Delete an unreferenced record", schema={
                "type": "object", "required": ["revision"], "properties": {"revision": properties["revision"]}})}
    for suffix, summary in (("engine/capabilities", "Supported online capabilities"),
                            ("engine/status", "Rendering worker status"), ("performance", "Session capacity")):
        paths[API_PREFIX + "/" + suffix] = {"get": operation(summary)}
    credentials = {"type": "object", "required": ["sessionId", "token"],
                   "properties": {"sessionId": {"type": "string"}, "token": {"type": "string"}}}
    paths[API_PREFIX + "/sessions"] = {"post": operation("Reserve a rendering session", "202", {
        "type": "object", "properties": {"initialScene": {"type": "string"}, "wsPort": {"type": "integer"},
                                       "profile": {"enum": ["720p30", "720p60", "1080p30", "1080p60"]}}})}
    for suffix in ("status", "stop"):
        paths[API_PREFIX + "/sessions/" + suffix] = {"post": operation("Session " + suffix, schema=credentials)}
    runtime_source = {"type": "object", "properties": {
        "url": {"type": "string"}, "path": {"type": "string"},
        "assetId": {"type": "integer", "minimum": 1}, "credit": {"type": "string"},
        "data": {}, "baseLayer": {}, "terrain": {}}}
    paths[API_PREFIX + "/sessions/resources"] = {"post": operation(
        "Create a temporary resource owned by the authenticated session", schema={
            "type": "object", "required": ["sessionId", "token", "kind", "options"],
            "properties": {**credentials["properties"], "kind": {"enum": ["globe", "tileset", "vector", "imagery", "terrain"]},
                           "options": runtime_source}})}
    paths[API_PREFIX + "/sessions/resources/remove"] = {"post": operation(
        "Release a temporary session resource", schema={
            "type": "object", "required": ["sessionId", "token", "id"],
            "properties": {**credentials["properties"], "id": {"type": "string"}}})}
    return {"openapi": "3.0.3", "info": {"title": "GeoCloud", "version": "unreleased"},
            "paths": paths, "components": {"schemas": schemas}}
