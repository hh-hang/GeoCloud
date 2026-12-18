"""CPU regression gate for real registry persistence and API behavior."""
import json
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import geocloud_api as api
from geocloud_catalog import Catalog, CatalogConflict, CatalogNotFound


class CatalogTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name).resolve()
        (self.root / "tileset.json").write_text('{"asset":{"version":"1.1"}}', encoding="utf-8")
        self.catalog = Catalog(self.root / "state" / "catalog.json", self.root)
        self.dataset = {"id": "city-tiles", "kind": "tileset", "path": "tileset.json"}
        self.scene = {"id": "city", "mode": "globe", "layers": [
            {"id": "buildings", "datasetId": "city-tiles"}]}

    def tearDown(self):
        self.directory.cleanup()

    def register_scene(self):
        self.catalog.put("datasets", self.dataset)
        return self.catalog.put("scenes", self.scene)[0]

    def test_records_persist_and_compile_to_native(self):
        scene = self.register_scene()
        restored = Catalog(self.catalog.path, self.root)
        self.assertEqual(restored.get("scenes", "city"), scene)
        native = json.loads(self.catalog.path.read_text(encoding="utf-8"))["native"]
        self.assertEqual(native["scenes"]["city"]["tileset"], str(self.root / "tileset.json"))

    def test_remote_tileset_url_rejects_embedded_credentials(self):
        with self.assertRaisesRegex(ValueError, "credentials"):
            self.catalog.put("datasets", {
                "id": "remote-tiles", "kind": "tileset",
                "url": "https://example.com/tileset.json?key=secret"})

    def test_runtime_tileset_resolves_bundled_agi_example(self):
        from geocloud_assets import load_examples, runtime_tilesets

        missing = {"demo": {"tileset": "missing/tileset.json", "layers": [
            {"id": "buildings", "datasetId": "local-tiles", "kind": "tileset", "runtime": True}]}}
        failed = runtime_tilesets(missing, self.root)[0]
        self.assertEqual(failed["error"], "tileset-config-invalid")

        repo = Path(__file__).resolve().parents[1]
        bundled = load_examples(repo / "examples/config/scenes.json")["tileset"]
        self.assertEqual(bundled["tileset"], "assets/demo/agi-hq-offset.json")
        self.assertEqual(bundled["terrainAssetId"], 1)
        self.assertNotIn("tilesetAssetId", bundled)
        self.assertNotIn("globeShow", bundled)
        self.assertEqual([layer["kind"] for layer in bundled["layers"]], ["imagery", "terrain", "tileset"])
        live = runtime_tilesets({"tileset": bundled}, repo)[0]
        self.assertEqual(live["id"], "buildings")
        self.assertEqual(live["source"], "https://pelican-public.s3.amazonaws.com/3dtiles/agi-hq/tileset.json")
        self.assertEqual(live["heightOffsetM"], -226)
        self.assertNotIn("assetId", live)

    def test_tileset_dataset_accepts_ion_asset_id(self):
        self.catalog.put("datasets", {"id": "osm-buildings", "kind": "tileset", "assetId": 96188})
        self.catalog.put("scenes", {"id": "ion-city", "mode": "globe", "layers": [
            {"id": "buildings", "datasetId": "osm-buildings", "runtime": True}]})
        native = json.loads(self.catalog.path.read_text(encoding="utf-8"))["native"]
        self.assertEqual(native["tilesets"]["osm-buildings"]["assetId"], 96188)

    def test_registration_is_idempotent_and_conflicting_ids_are_rejected(self):
        first = self.catalog.put("datasets", self.dataset)[0]
        same, created = self.catalog.put("datasets", self.dataset)
        self.assertEqual(first, same)
        self.assertFalse(created)
        with self.assertRaises(CatalogConflict):
            self.catalog.put("datasets", {**self.dataset, "name": "different"})

    def test_scene_references_prevent_dataset_deletion(self):
        self.register_scene()
        with self.assertRaises(CatalogConflict):
            self.catalog.delete("datasets", "city-tiles", 1)
        self.catalog.delete("scenes", "city", 1)
        self.catalog.delete("datasets", "city-tiles", 1)
        with self.assertRaises(CatalogNotFound):
            self.catalog.get("datasets", "city-tiles")

    def test_simultaneous_saves_accept_one_observed_revision(self):
        record = self.register_scene()

        def save(name):
            try:
                return self.catalog.put("scenes", {**record, "name": name}, update=True)[0]["revision"]
            except CatalogConflict:
                return "conflict"

        with ThreadPoolExecutor(max_workers=2) as executor:
            results = list(executor.map(save, ["one", "two"]))
        self.assertCountEqual(results, [2, "conflict"])

    def test_invalid_input_does_not_change_the_catalog(self):
        before = self.catalog.path.read_bytes()
        for dataset in (
                {**self.dataset, "path": "../outside.json"},
                {"id": "site-model", "kind": "model", "path": "site.glb"},
                {"id": "imagery", "kind": "imagery", "url": "file:///etc/passwd"},
                {"id": "imagery", "kind": "imagery", "url": "https://example.com/?token=secret"},
                {"id": "imagery", "kind": "imagery", "assetId": True},
                {"id": "data", "kind": "unknown", "path": "tileset.json"}):
            with self.assertRaises(ValueError):
                self.catalog.put("datasets", dataset)
        with self.assertRaises(ValueError):
            self.catalog.put("scenes", self.scene)
        with self.assertRaises(ValueError):
            self.catalog.put("scenes", {**self.scene, "mode": "model", "layers": []})
        self.assertEqual(before, self.catalog.path.read_bytes())

    def test_invalid_dataset_change_preserves_referenced_scene(self):
        self.register_scene()
        (self.root / "vector.geojson").write_text('{"type":"FeatureCollection","features":[]}')
        with self.assertRaises(ValueError):
            self.catalog.put("datasets", {"id": "city-tiles", "kind": "vector",
                                         "path": "vector.geojson", "revision": 1}, update=True)
        self.assertEqual(self.catalog.get("datasets", "city-tiles")["kind"], "tileset")

    def test_scene_keeps_multiple_tilesets_imagery_and_vectors_with_one_terrain(self):
        (self.root / "roads.geojson").write_text('{"type":"FeatureCollection","features":[]}', encoding="utf-8")
        (self.root / "sites.geojson").write_text('{"type":"FeatureCollection","features":[]}', encoding="utf-8")
        (self.root / "more.json").write_text('{"asset":{"version":"1.1"}}', encoding="utf-8")
        for dataset in (
                {"id": "roads", "kind": "vector", "path": "roads.geojson"},
                {"id": "sites", "kind": "vector", "path": "sites.geojson"},
                {"id": "south", "kind": "imagery", "url": "https://example.com/south/{z}/{x}/{y}.png", "credit": "South"},
                {"id": "north", "kind": "imagery", "url": "https://example.com/north/{z}/{x}/{y}.png", "credit": "North"},
                {"id": "dem", "kind": "terrain", "assetId": 1},
                {"id": "more-tiles", "kind": "tileset", "path": "more.json"}):
            self.catalog.put("datasets", dataset)
        self.catalog.put("datasets", self.dataset)
        self.catalog.put("scenes", {"id": "mixed", "mode": "globe", "layers": [
            {"id": "buildings", "datasetId": "city-tiles", "runtime": True},
            {"id": "blocks", "datasetId": "more-tiles", "runtime": True},
            {"id": "roads", "datasetId": "roads"},
            {"id": "sites", "datasetId": "sites"},
            {"id": "south", "datasetId": "south"},
            {"id": "north", "datasetId": "north"},
            {"id": "dem", "datasetId": "dem"},
        ]})
        native = json.loads(self.catalog.path.read_text(encoding="utf-8"))["native"]["scenes"]["mixed"]
        self.assertEqual(native["activeTilesets"], ["buildings", "blocks"])
        self.assertEqual([layer["id"] for layer in native["vectorLayers"]], ["roads", "sites"])
        self.assertEqual([layer["id"] for layer in native["imageryLayers"]], ["south", "north"])
        self.assertEqual(native["terrainAssetId"], 1)
        self.assertNotIn("tileset", native)
        self.catalog.put("datasets", {"id": "dem-b", "kind": "terrain", "assetId": 2})
        with self.assertRaises(ValueError):
            self.catalog.put("scenes", {"id": "two-dem", "mode": "globe", "layers": [
                {"id": "a", "datasetId": "dem"}, {"id": "b", "datasetId": "dem-b"}]})

    def test_returned_data_is_a_copy(self):
        original = self.register_scene()
        original["layers"].clear()
        self.assertEqual(len(self.catalog.get("scenes", "city")["layers"]), 1)

    def test_dataset_update_changes_the_native_scene_revision(self):
        self.register_scene()
        before = json.loads(self.catalog.path.read_text(encoding="utf-8"))["native"]["scenes"]["city"]["revision"]
        record = self.catalog.get("datasets", "city-tiles")
        self.catalog.put("datasets", {**record, "name": "updated"}, update=True)
        after = json.loads(self.catalog.path.read_text(encoding="utf-8"))["native"]["scenes"]["city"]["revision"]
        self.assertNotEqual(before, after)


    def test_deleted_default_scene_does_not_reserve_a_session(self):
        import logging
        from types import SimpleNamespace
        from geocloud_service import CentralWorker

        self.register_scene()
        worker = CentralWorker(self.root / "renderer.exe", self.root / "work", {},
                               18081, 18082, logging.getLogger("test"),
                               content_root=self.root, scene_sharing="independent",
                               catalog_file=self.catalog.path, example_id="city", max_sessions=1)
        worker.child = SimpleNamespace(pid=123, poll=lambda: None)
        for slot in worker.slots:
            slot["nativeAlive"] = True
        worker.catalog.delete("scenes", "city", 1)
        with self.assertRaises(CatalogNotFound):
            worker.attach()
        self.assertEqual(worker.pool()["active"], 0)
        lease = worker.attach(initial_scene="empty")
        self.assertEqual(lease["sceneId"], "empty")
        with self.assertRaisesRegex(RuntimeError, "No free session slots"):
            worker.attach(initial_scene="empty")
        self.assertEqual(worker.pool()["active"], 1)

    def test_api_returns_real_records_and_passes_session_arguments(self):
        self.register_scene()
        worker = SimpleNamespace(catalog=self.catalog, stream_profile="720p30")
        code, body = api.route_get("/api/scenes/city", worker)
        self.assertEqual(code, 200)
        self.assertEqual(body["scene"]["id"], "city")
        captured = []

        def attach(profile, port, scene):
            captured.append((profile, port, scene))
            return {"sessionId": "owned-session", "token": "test"}

        worker.attach = attach
        request = {"initialScene": "city", "wsPort": 18081}
        code, body = api.route_post("/api/sessions", request, worker)
        self.assertEqual(code, 202)
        self.assertEqual(body["protocolVersion"], 1)
        code, legacy = api.route_post("/api/session", {**request, "profile": None}, worker)
        self.assertEqual(code, 202)
        self.assertNotIn("protocolVersion", legacy)
        self.assertEqual(captured, [("720p30", 18081, "city"), (None, 18081, "city")])
        with self.assertRaisesRegex(ValueError, "Unsupported video profile"):
            api.route_post("/api/sessions", {**request, "profile": None}, worker)
        for route in ("entities", "spatial/query"):
            code, body = api.route_post("/api/" + route, {}, worker)
            self.assertEqual(code, 501)
            self.assertNotIn("accepted", body)

    def test_api_rejects_id_mismatch_and_documents_real_schemas(self):
        worker = SimpleNamespace(catalog=self.catalog)
        with self.assertRaises(ValueError):
            api.route_post("/api/datasets/other", self.dataset, worker, method="PUT")
        doc = api.openapi_document()
        self.assertIn("/api/scenes/{id}", doc["paths"])
        self.assertIn("Dataset", doc["components"]["schemas"])
        self.assertFalse(api.capabilities()["entityCollection"])


    def test_http_routes_reach_catalog_sessions_and_temporary_resources(self):
        import threading
        from http.server import ThreadingHTTPServer
        from urllib.request import Request, urlopen
        from geocloud_service import make_handler

        self.register_scene()
        resource_calls = []

        def runtime_resource(body, remove=False):
            resource_calls.append((body, remove))
            return {"removed": body["id"]} if remove else {
                "resource": {"id": "owned-resource", "kind": body["kind"]}}

        worker = SimpleNamespace(
            catalog=self.catalog, allowed_origins=(), stream_profile="720p30",
            public_state=lambda: {"workerGeneration": 1},
            attach=lambda profile, port, scene: {"sessionId": "owned", "token": "test"},
            status=lambda body: {"state": "streaming"},
            stop_session=lambda sid, token: {"stopped": sid},
            runtime_resource=runtime_resource)
        handler = make_handler(worker, self.root, self.root)
        handler.log_message = lambda *args: None
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        base = "http://127.0.0.1:" + str(server.server_port)

        def request(method, route, body=None):
            data = None if body is None else json.dumps(body).encode()
            req = Request(base + route, data=data, method=method,
                          headers={"Content-Type": "application/json"})
            with urlopen(req, timeout=5) as response:
                return response.status, json.load(response)

        code, body = request("GET", "/api/scenes/city")
        self.assertEqual((code, body["scene"]["id"]), (200, "city"))
        self.assertNotIn("apiVersion", body)
        _, status = request("GET", "/api/engine/status")
        _, legacy_status = request("GET", "/api/status")
        self.assertEqual(status, legacy_status)
        self.assertEqual(request("GET", "/api/performance"), (200, status))
        _, doc = request("GET", "/api/openapi.json")
        self.assertIn("/api/sessions/resources", doc["paths"])

        code, record = request("POST", "/api/datasets",
                               {**self.dataset, "id": "http-tiles"})
        self.assertEqual(code, 201)
        code, saved = request("PUT", "/api/datasets/http-tiles",
                              {**record["dataset"], "name": "Updated"})
        self.assertEqual((code, saved["dataset"]["revision"]), (200, 2))
        code, _ = request("DELETE", "/api/datasets/http-tiles", {"revision": 2})
        self.assertEqual(code, 200)

        code, lease = request("POST", "/api/sessions", {"initialScene": "city"})
        self.assertEqual(code, 202)
        credentials = {key: lease[key] for key in ("sessionId", "token")}
        body = {**credentials, "kind": "globe", "options": {}}
        code, resource = request("POST", "/api/sessions/resources", body)
        self.assertEqual((code, resource["resource"]["id"]), (200, "owned-resource"))
        removal = {**credentials, "id": "owned-resource"}
        code, _ = request("POST", "/api/sessions/resources/remove", removal)
        self.assertEqual(code, 200)
        self.assertEqual(resource_calls, [(body, False), (removal, True)])
        _, state = request("POST", "/api/sessions/status", credentials)
        self.assertEqual(state["state"], "streaming")
        self.assertEqual(request("POST", "/api/session/status", credentials), (200, state))
        _, result = request("POST", "/api/sessions/stop", credentials)
        self.assertEqual(result["stopped"], "owned")
        self.assertEqual(request("POST", "/api/session/stop", credentials), (200, result))

    def test_startup_resolves_bundled_examples_for_globe_mode(self):
        import logging
        from geocloud_service import CentralWorker

        content = Path(__file__).resolve().parents[1]
        args = (self.root / "worker", self.root / "startup", {}, 18081, 18082, logging.getLogger(__name__))
        worker = CentralWorker(*args, content_root=content, scene_sharing="independent",
                               startup_example="tileset", desktop_preview=True)
        self.assertEqual((worker.example_id, worker.scene_mode), ("tileset", "globe"))
        self.assertIsNone(worker.tileset)
        self.assertEqual(worker.example_env["GEOCLOUD_CESIUM_ION_ASSET"], "1")
        self.assertEqual(worker.runtime_tilesets[0]["id"], "buildings")
        self.assertEqual(
            worker.runtime_tilesets[0]["source"],
            "https://pelican-public.s3.amazonaws.com/3dtiles/agi-hq/tileset.json")
        self.assertNotIn("assetId", worker.runtime_tilesets[0])
        native = json.loads(worker.catalog.path.read_text(encoding="utf-8"))["native"]["scenes"]["tileset"]
        self.assertNotIn("globeShow", native)
        self.assertEqual(worker.env["GEOCLOUD_DESKTOP_PREVIEW"], "1")

        worker = CentralWorker(*args, content_root=content, scene_sharing="shared", startup_example="geojson")
        self.assertEqual((worker.example_id, worker.scene_mode), ("geojson", "globe"))
        self.assertNotIn("GEOCLOUD_VECTOR_LAYER_ID", worker.example_env)
        self.assertNotIn("GEOCLOUD_VECTOR", worker.example_env)
        with self.assertRaisesRegex(ValueError, "Unknown example: model"):
            CentralWorker(*args, content_root=content, scene_sharing="shared", startup_example="model")
        with self.assertRaisesRegex(ValueError, "Only globe scene mode is supported"):
            CentralWorker(*args, content_root=content, scene_sharing="shared", scene_mode="model")

    def test_pure_framework_mode_starts_without_examples_or_web_root(self):
        import logging
        import threading
        from http.server import ThreadingHTTPServer
        from urllib.error import HTTPError
        from urllib.request import urlopen
        from geocloud_service import CentralWorker, make_handler

        worker = CentralWorker(self.root / "worker", self.root / "pure-work", {},
                               18081, 18082, None, logging.getLogger(__name__),
                               content_root=self.root, scene_sharing="independent")
        self.assertEqual(worker.examples, {})
        self.assertEqual(worker.example_id, "empty")
        self.assertEqual([scene["id"] for scene in worker.catalog.list("scenes")], ["empty"])
        self.assertEqual(worker.catalog.list("datasets"), [])

        handler = make_handler(worker, None, None)
        handler.log_message = lambda *args: None
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        base = "http://127.0.0.1:" + str(server.server_port)

        with urlopen(base + "/", timeout=5) as response:
            self.assertEqual(response.status, 200)
            info = json.load(response)
            self.assertEqual((info["service"], info["webRoot"]), ("GeoCloud", None))
            self.assertNotIn("sdk", info)
        for route in ("/web/dist/index.js", "/tileset.html"):
            with self.assertRaises(HTTPError) as missing:
                urlopen(base + route, timeout=5)
            self.assertEqual(missing.exception.code, 404)

    def test_startup_summary_reports_ports_and_mode(self):
        import logging
        from geocloud_service import CentralWorker, startup_summary_lines

        worker = CentralWorker(self.root / "worker", self.root / "summary-work",
                               {"GEOCLOUD_HEIGHT": "720", "GEOCLOUD_WORKER_FPS": "30"},
                               18081, 18082, logging.getLogger(__name__),
                               content_root=self.root, scene_sharing="independent",
                               allowed_origins=("https://app.example.com",))
        lines = "\n".join(startup_summary_lines(
            host="0.0.0.0", http_port=8080, ws_port=18081, ws_b=18082,
            udp_base=41000, worker=worker, web_root=None))
        self.assertIn("纯后端渲染 API 服务", lines)
        self.assertIn("TCP 8080, 18081, 18082 | UDP 41000-41199", lines)
        self.assertIn("https://app.example.com", lines)


if __name__ == "__main__":
    unittest.main()
