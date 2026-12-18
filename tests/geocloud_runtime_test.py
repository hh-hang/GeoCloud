"""Runtime resource ownership, download policy and cleanup regression checks."""
import functools
import json
import sys
import tempfile
import threading
import unittest
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from geocloud_catalog import Catalog
from geocloud_runtime import AssetOrigins, SessionResources


class RuntimeTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name).resolve()
        self.assets = self.root / "assets"
        self.assets.mkdir()
        (self.assets / "tileset.json").write_text('{"asset":{"version":"1.1"}}', encoding="utf-8")
        self.catalog = Catalog(self.root / "catalog.json", self.assets)
        self.requests = []
        owner = self
        class Handler(SimpleHTTPRequestHandler):
            def log_message(self, *args):
                pass
            def do_GET(self):
                owner.requests.append(self.path)
                if self.path == "/redirect.json":
                    self.send_response(302)
                    self.send_header("Location", "http://localhost:" + str(self.server.server_port) + "/tileset.json")
                    self.end_headers()
                    return
                return super().do_GET()
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, directory=str(self.assets)))
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.origin = "http://127.0.0.1:" + str(self.server.server_port)
        self.resources = []

    def session(self, name="a", origins=None):
        resource = SessionResources(self.catalog, self.root / "sessions" / name,
                                    (self.origin,) if origins is None else origins)
        self.resources.append(resource)
        return resource

    def tearDown(self):
        for resource in self.resources:
            resource.close(wait=True)
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
        self.directory.cleanup()

    def test_globe_is_temporary_and_session_indices_are_isolated(self):
        before = self.catalog.path.read_bytes()
        a, b = self.session("a"), self.session("b")
        earth = a.create("globe", {})
        other = b.create("globe", {"baseLayer": True, "terrain": True})
        native_a = json.loads(a.path.read_text())["native"]["scenes"]
        native_b = json.loads(b.path.read_text())["native"]["scenes"]
        self.assertIn(earth["id"], native_a)
        self.assertNotIn(other["id"], native_a)
        self.assertNotIn(earth["id"], native_b)
        self.assertEqual(native_b[other["id"]]["terrainAssetId"], 1)
        self.assertEqual(native_b[other["id"]]["imageryAssetId"], 2)
        a.remove(earth["id"])
        self.assertNotIn(earth["id"], json.loads(a.path.read_text())["native"]["scenes"])
        self.assertEqual(before, self.catalog.path.read_bytes())

    def test_worker_resources_require_the_owner_and_release_on_detach(self):
        import logging
        from types import SimpleNamespace
        from geocloud_catalog import CatalogNotFound
        from geocloud_service import CentralWorker
        worker = CentralWorker(self.root / "renderer.exe", self.root / "worker", {},
                               18081, 18082, logging.getLogger("test"),
                               content_root=self.assets, scene_sharing="independent",
                               catalog_file=self.catalog.path)
        worker.child = SimpleNamespace(pid=123, poll=lambda: None)
        for slot in worker.slots:
            slot["nativeAlive"] = True
        a, b = worker.attach(initial_scene="empty"), worker.attach(initial_scene="empty")
        self.resources.extend(slot["resources"] for slot in worker.slots)
        earth = worker.runtime_resource({**a, "kind": "globe", "options": {}})["resource"]
        with self.assertRaises(PermissionError):
            worker.runtime_resource({**a, "token": "wrong", "kind": "globe", "options": {}})
        with self.assertRaises(CatalogNotFound):
            worker.runtime_resource({**b, "id": earth["id"]}, remove=True)
        runtime = worker.slots[0]["resources"]
        pointer = Path(str(worker.slots[0]["ctrl"]) + ".runtime-catalog")
        self.assertTrue(pointer.is_file())
        worker._clear_slot(worker.slots[0], "test-detach")
        self.assertFalse(pointer.exists())
        self.assertTrue(runtime.cleaned.wait(3))
        self.assertFalse(runtime.root.exists())
        with self.assertRaises(PermissionError):
            worker.runtime_resource({**a, "kind": "globe", "options": {}})

    def test_local_tilesets_stay_inside_content_root(self):
        resource = self.session()
        tileset = resource.create("tileset", {"path": "tileset.json"})
        ion_tileset = resource.create("tileset", {"assetId": 96188})
        runtime_tiles = json.loads(resource.path.read_text())["native"]["scenes"]["empty"]["runtimeTilesets"]
        self.assertTrue(any(item["id"] == tileset["id"] for item in runtime_tiles))
        self.assertTrue(any(item["id"] == ion_tileset["id"] and item.get("assetId") == 96188 for item in runtime_tiles))
        resource.remove(ion_tileset["id"])
        resource.remove(tileset["id"])
        self.assertTrue((self.assets / "tileset.json").is_file())
        with self.assertRaises(ValueError):
            resource.create("tileset", {"path": "../outside.json"})
        with self.assertRaises(ValueError):
            resource.create("tileset", {"path": "tileset.json", "id": "override"})
        (self.assets / "model.glb").write_bytes(b"glTF\x02\x00\x00\x00" + b"\x00" * 20)
        created = resource.create("model", {"path": "model.glb"})
        models = json.loads(resource.path.read_text(encoding="utf-8"))["native"]["models"]
        self.assertIn(created["id"], models)
        self.assertTrue(str(models[created["id"]]["path"]).endswith("model.glb"))
        with self.assertRaisesRegex(ValueError, r"\.glb or \.gltf"):
            resource.create("model", {"path": "tileset.json"})
        with self.assertRaises(ValueError):
            resource.create("model", {"path": "../outside.glb"})
        with self.assertRaisesRegex(ValueError, "Unsupported session resource type"):
            resource.create("shader", {"path": "model.glb"})

    def test_runtime_vector_imagery_and_terrain_resources(self):
        (self.assets / "zone.geojson").write_text(
            '{"type":"FeatureCollection","features":[{"type":"Feature","geometry":{"type":"Point","coordinates":[112.94,28.23]},"properties":{"name":"CS"}}]}',
            encoding="utf-8",
        )
        resource = self.session()
        vec_path = resource.create("vector", {"path": "zone.geojson"})
        vec_data = resource.create("vector", {"data": {"type": "FeatureCollection", "features": []}})
        vec_url = resource.create("vector", {"url": self.origin + "/zone.geojson"})
        img = resource.create("imagery", {"url": self.origin + "/{z}/{x}/{y}.png"})
        ter = resource.create("terrain", {"url": self.origin + "/terrain"})
        native = json.loads(resource.path.read_text())["native"]
        self.assertIn(vec_path["id"], native["vectors"])
        self.assertIn(vec_data["id"], native["vectors"])
        self.assertIn(vec_url["id"], native["vectors"])
        self.assertIn(img["id"], native["imagery"])
        self.assertIn(ter["id"], native["terrain"])
        with self.assertRaises(PermissionError):
            self.session(origins=()).create("vector", {"url": self.origin + "/zone.geojson"})
        with self.assertRaises(PermissionError):
            self.session(origins=()).create("imagery", {"url": self.origin + "/{z}/{x}/{y}.png"})
        resource.remove(vec_path["id"])
        resource.remove(vec_data["id"])
        resource.remove(vec_url["id"])
        resource.remove(img["id"])
        resource.remove(ter["id"])

    def test_urls_need_an_explicit_server_origin(self):
        with self.assertRaises(PermissionError):
            self.session(origins=()).create("tileset", {"url": self.origin + "/tileset.json"})
        self.assertEqual(self.requests, [])

    def test_redirect_to_an_unlisted_origin_is_not_followed(self):
        policy = AssetOrigins((self.origin,))
        with self.assertRaises(PermissionError):
            policy.opener().open(self.origin + "/redirect.json", timeout=3)
        self.assertEqual(self.requests, ["/redirect.json"])

    def test_closing_a_session_cleans_its_directory(self):
        resource = self.session()
        resource.create("tileset", {"path": "tileset.json"})
        resource.close()
        self.assertTrue(resource.cleaned.wait(3))
        self.assertFalse(resource.root.exists())


if __name__ == "__main__":
    unittest.main()
