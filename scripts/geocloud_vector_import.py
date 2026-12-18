"""MapGIS / GDAL vector import via the local mapgis-sidecar service."""
import json
import math
import shutil
import uuid
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen

DEFAULT_SIDECAR = "http://127.0.0.1:5055"
IMPORTS_DIR = "_imports"


def sidecar_base(env=None):
    import os
    env = env or os.environ
    return (env.get("GEOCLOUD_MAPGIS_SIDECAR_URL") or DEFAULT_SIDECAR).rstrip("/")


def _request(method, url, *, data=None, headers=None, timeout=120):
    req = Request(url, data=data, method=method, headers=headers or {})
    try:
        with urlopen(req, timeout=timeout) as response:
            body = response.read()
            ctype = response.headers.get("Content-Type", "")
            return response.status, body, ctype, dict(response.headers.items())
    except HTTPError as error:
        body = error.read() if error.fp else b""
        try:
            payload = json.loads(body.decode("utf-8", errors="replace") or "{}")
            message = payload.get("message") or payload.get("error") or error.reason
        except Exception:
            message = body.decode("utf-8", errors="replace") or str(error.reason)
        raise RuntimeError(message) from error
    except URLError as error:
        raise RuntimeError(
            "MapGIS sidecar 不可用（" + sidecar_base() + "）：" + str(error.reason)
        ) from error


def health(env=None):
    status, body, _, _ = _request("GET", sidecar_base(env) + "/health", timeout=5)
    if status != 200:
        raise RuntimeError("sidecar health failed")
    return json.loads(body.decode("utf-8"))


def presets(env=None):
    status, body, _, _ = _request("GET", sidecar_base(env) + "/crs/presets")
    return json.loads(body.decode("utf-8"))


def formats(env=None):
    status, body, _, _ = _request("GET", sidecar_base(env) + "/formats")
    return json.loads(body.decode("utf-8"))


def convert_multipart(raw_body, content_type, env=None):
    status, body, _, _ = _request(
        "POST",
        sidecar_base(env) + "/convert",
        data=raw_body,
        headers={"Content-Type": content_type},
        timeout=300,
    )
    return json.loads(body.decode("utf-8"))


def export_layer(layer_id, driver=None, ext=None, env=None):
    query = {}
    if driver:
        query["driver"] = driver
    if ext:
        query["ext"] = ext
    url = sidecar_base(env) + "/export/" + layer_id
    if query:
        url += "?" + urlencode(query)
    status, body, ctype, headers = _request("GET", url, timeout=300)
    filename = "export.zip"
    disposition = headers.get("Content-Disposition") or headers.get("content-disposition") or ""
    if "filename=" in disposition:
        filename = disposition.split("filename=", 1)[1].strip().strip('"')
    return body, ctype or "application/zip", filename


def delete_layer(layer_id, env=None):
    try:
        _request("DELETE", sidecar_base(env) + "/layers/" + layer_id, timeout=30)
    except RuntimeError:
        pass


def camera_from_bounds(bounds):
    if not isinstance(bounds, dict):
        return None
    try:
        min_x = float(bounds["minX"])
        min_y = float(bounds["minY"])
        max_x = float(bounds["maxX"])
        max_y = float(bounds["maxY"])
    except (KeyError, TypeError, ValueError):
        return None
    if not all(math.isfinite(v) for v in (min_x, min_y, max_x, max_y)):
        return None
    lon = (min_x + max_x) / 2.0
    lat = (min_y + max_y) / 2.0
    span = max(abs(max_x - min_x), abs(max_y - min_y), 1e-4)
    range_m = max(span * 111_000.0 * 1.8, 800.0)
    if abs(lon) > 180 or abs(lat) > 90 or not 0 < range_m <= 1e9:
        return None
    return {"lon": lon, "lat": lat, "rangeM": range_m}


def imports_root(content_root):
    root = Path(content_root).resolve() / IMPORTS_DIR
    root.mkdir(parents=True, exist_ok=True)
    return root


def write_import_geojson(content_root, geojson_text, file_name="layer.geojson"):
    import_id = uuid.uuid4().hex
    folder = imports_root(content_root) / import_id
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / "layer.geojson"
    path.write_text(geojson_text, encoding="utf-8")
    meta = folder / "source.txt"
    meta.write_text(file_name or "layer", encoding="utf-8")
    rel = (IMPORTS_DIR + "/" + import_id + "/layer.geojson").replace("\\", "/")
    return import_id, rel, path


def remove_import_files(content_root, import_id):
    folder = imports_root(content_root) / import_id
    if folder.is_dir():
        shutil.rmtree(folder, ignore_errors=True)
