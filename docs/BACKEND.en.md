# Backend Architecture, Deployment & API

[中文](BACKEND.md) | English

This guide covers the GeoCloud backend process architecture, dependencies, source builds, pure-backend packaging and deployment, REST API, and C++ embedded SDK. For browser SDK usage, see [Frontend Integration & SDK Guide](FRONTEND.en.md).

---

## Architecture & Processes

Data loading, scene graph evaluation, GPU rendering, and video encoding all stay on the server; the browser handles only video decoding, input events, and application UI.

- **Python control plane** ([geocloud_service.py](../scripts/geocloud_service.py)): Serves HTTP/REST endpoints, optionally hosts static files, manages up to 2 session slots, persists catalog registries and temporary runtime resources, supervises the native worker, and issues ephemeral TURN credentials.
- **C++ native engine** (`geocloud_server.exe`, entry point [main.cpp](../src/render/main.cpp)): Owns a single Vulkan device and submission queue, driving Cesium Native globe/terrain/imagery/3D Tiles scheduling, VSG offscreen rendering, hardware video encoding (dual NVIDIA CUDA/NVENC and AMD AMF Vulkan backends with automatic GPU detection), and WebRTC streaming.
- **External vector-import sidecar** (optional): The control plane exposes `/api/vector-import/*` proxy endpoints for an externally hosted MapGIS / GDAL conversion service, defaulting to `http://127.0.0.1:5055` (`GEOCLOUD_MAPGIS_SIDECAR_URL`).
- **C++ embedded layer**: `include/geocloud/` provides the embedded engine facade, scene documents, and compile-time plugin registration (independent from the HTTP control plane).

### One Viewer, One Video Stream

- Calling `viewer.init()` reserves 1 managed slot (up to 2 per server). In independent mode, each slot has its own base scene, camera, encoder, and WebRTC peer connection, keeping the stream alive across scene switches; Shared mode keeps a shared base scene for side-by-side testing.
- Temporary resources are tracked by [geocloud_runtime.py](../scripts/geocloud_runtime.py) without polluting the persistent catalog and are cleaned up on scene switch or disconnect. Persistent datasets and scenes are atomically written by [geocloud_catalog.py](../scripts/geocloud_catalog.py) to `CatalogFile` (one file per service process).

### Rendering Pipeline & Real-Time Protocol

The server ray marches cumulus clouds in a spherical shell at half resolution, applies sky lighting and aerial perspective, reprojects the previous frame, and upsamples using scene depth. Clouds and ground shadows share a weather field driven by simulation time. Fading starts at a camera altitude of about 35 km. After initialization, the server skips cloud ray marching, temporal filtering, and history updates above about 90 km, when clouds are disabled, or when coverage or density is zero.

The workbench UTC+0 time controls reuse the existing `setEnvironment` clock fields. Playback advances on the backend. The panel interpolates the control time locally from clock parameters and sends updates only on user actions. The displayed control time may lead the video due to rendering and transport latency. The panel adds no REST endpoints or resource schema.

Aerial perspective blends the lookup table with direct integration before the last valid distance sample, avoiding a fixed-distance arc. Both paths share scattering phase parameters and lighting intensity. LUT integration stops at the ground surface.

The C++ backend and browser SDK both default to a cloud amount control of `0.36`. This value was selected using ground and above-cloud captures for a fair-weather appearance with scattered clouds. It has not been calibrated against observed cloud cover. The cumulus threshold, cloud shape, lighting, and cirrus streaks stay as they were. Cloud amount is no longer shifted by latitude, land and ocean, or thousand-kilometer clear and cloudy regions, so the same local weather is used everywhere. A fixed simulation time reproduces the same weather. Advancing time drives advection and gradual evolution. These are procedural approximations, not forecasts or observations. `coverage` is not a calibrated coverage percentage.

Third-party open-source licenses and notices are listed in `licenses/THIRD_PARTY_NOTICES.md`. Runtime packages do not require `assets/`.

Cesium Native selects and streams globe, terrain, imagery, and tilesets → VSG/Vulkan renders RGBA offscreen → NVIDIA path converts via CUDA and encodes with NVENC, while AMD path converts via AMF Vulkan VideoConverter and encodes with AMD AMF (H.265/H.264) → WebRTC streams to the browser. Codec negotiation respects browser capabilities up to the server `-Resolution` and `-FPS` limits; use `-VideoBackend auto|nvenc|amf` or `GEOCLOUD_VIDEO_BACKEND` to override backend selection.

WebSocket carries SDP / ICE signaling; scene and camera interactions travel over the `camera` DataChannel using JSON messages (protocol parsers in [geo_control_protocol.h](../src/geo/geo_control_protocol.h) and [geo_layer_protocol.h](../src/geo/geo_layer_protocol.h)):
- Client → Server: `geo-scene`, `geo-camera` (`flyTo`/`setView`/`lookAt`/`orbit`/`zoom`/`pan` with optional `heading`/`pitch`/`duration`; a `requestId` receives `geo-camera-result`, `complete` when a flight ends and `cancelled` when it is interrupted. `worldToWindow` projects ECEF through the camera of the given `presentedFrameId`), `geo-pick` (`requestId` + `presentedFrameId` + normalized coordinates), `geo-layer` (`addTileset`/`removeTileset`/`setHeightOffset`/`setTilesetVisible`, imagery `addImagery`/`removeImagery`/`setImageryVisible`/`setOpacity`/`move`, `setTerrain`, vector `addVector`/`removeVector`/`add`/`remove`/`setVisible`/`list`).
- Server → Client: `geo-scene-result`, `geo-layer-result`, `geo-layer-catalog`, `geo-pick-result`, `presented-frame` (with camera telemetry), `quality-state`, `geo-imagery-credit`, `render-stats`.

---

## Requirements & Dependencies

### Target Server Runtime Requirements

To run a packaged pure-backend distribution, the target machine only needs:
- **OS**: Windows x64
- **GPU & Driver**: Compatible NVIDIA GPU (CUDA 12 / NVENC capable) or AMD Radeon GPU (driver with `amfrt64.dll` / AMF runtime)
- **Runtime Software**: Python 3 and Microsoft Visual C++ x64 Redistributable

### Additional Build-From-Source Requirements

Building from source additionally requires Git, Visual Studio (Desktop development with C++), CMake, and Node.js (when rebuilding `web/`).
- **For NVIDIA NVENC support**: CUDA Toolkit and NVIDIA Video Codec SDK (`-SdkRoot`).
- **For AMD-only development machines**: No CUDA Toolkit or NVIDIA Video Codec SDK is needed — pass `-WithoutCuda` (or omit `-SdkRoot` for automatic AMF-only configuration); AMF headers are automatically fetched into `.local-deps/amf` by `scripts/install_deps.ps1` (MIT, override via `-AmfRoot`).

Core C++ / Web dependencies (pinned in root `vcpkg.json`, `scripts/install_deps.ps1`, and `scripts/build_cesium_native.ps1`; operational 3D Tiles data is never bundled in releases):

| Dependency | Purpose | Typical License |
| --- | --- | --- |
| Vulkan | GPU rendering device & pipeline | Khronos / Apache-2.0 |
| VSG / vsgXchange | Scene graph / glTF | MIT |
| CUDA + NVENC (optional) | NVIDIA GPU memory interop / hardware video encoding | NVIDIA |
| AMD AMF Headers (optional, auto-fetched) | AMD Vulkan color conversion / hardware video encoding (loads driver `amfrt64.dll`) | MIT |
| LibDataChannel | WebRTC media & DataChannel | MPL-2.0 |
| Cesium Native (optional) | Globe, terrain, 3D Tiles scheduling | Apache-2.0 |
| GDAL (+ PROJ) | GeoTIFF / CRS & vector formats | MIT/X, etc. |
| Draco | Mesh compression decoding | Apache-2.0 |
| GeographicLib / nlohmann_json | Geodesic math / JSON | MIT |
| TypeScript (dev only) | Builds `@geocloud/web` | Apache-2.0 |

---

## Building from Source & Verification

### Building the Backend

First-time dependency bootstrap (vcpkg + Cesium Native) and `geocloud_server` build:

~~~powershell
# NVIDIA (builds both NVENC + AMF backends; auto-selects at runtime)
.\scripts\build.ps1 -Setup -SdkRoot 'C:\SDK\Video_Codec_SDK'

# AMD machine (no CUDA or NVENC SDK required; AMF-only build)
.\scripts\build.ps1 -Setup -WithoutCuda
~~~

- **Incremental server build** (builds only `geocloud_server.exe`, skipping test binaries):
  ~~~powershell
  .\scripts\build.ps1 -BuildOnly -Target geocloud_server
  ~~~
- **Reconfigure project** (for example when targeting a different CUDA GPU architecture):
  ~~~powershell
  .\scripts\build.ps1 -ConfigureOnly -SdkRoot 'C:\SDK\Video_Codec_SDK' -CudaArchitectures '89'
  .\scripts\build.ps1 -BuildOnly -Target geocloud_server
  ~~~
  `BuildDir`, `VcpkgRoot`, `AmfRoot`, `Generator`, `CesiumRoot`, `InstalledDir`, `UseInstalledDependencies`, `WithoutCesium`, `WithoutCuda`, and `WithoutAmf` retain their configuration behavior; omitting `-Target` (outside `-Setup`) builds all default CMake targets including C++ unit tests.

### Building the Browser Package (after editing `web/src/`)

~~~powershell
npm ci --prefix web
npm run build --prefix web
~~~

### Automated Checks & Browser Video Verification

CPU-side regression checks run without a GPU service (use `py -3` instead of `python` on Windows if needed):

~~~powershell
.\tests\build_script_test.ps1
python -B tests/geocloud_api_test.py
python -B tests/geocloud_runtime_test.py
python -B scripts/generate_openapi.py --check
npm test --prefix web
~~~

End-to-end WebRTC browser checks require a running backend with two free session slots:

~~~powershell
$env:GEOCLOUD_TEST_URL = 'http://127.0.0.1:8080'
npm run test:viewer --prefix web
npm run test:browser --prefix web
npm run test:atmosphere --prefix web
npm run test:time-controls --prefix web
npm run test:time-controls:live --prefix web
~~~

Use `GEOCLOUD_TEST_VECTOR` to point to a custom vector path and `GEOCLOUD_TEST_TILESET` to specify an enabled 3D Tiles URL dataset.

---

## Pure-Backend Packaging & Server Deployment

> If deploying from a prebuilt `GeoCloud-win-x64.zip` downloaded from **GitHub Releases**, extract it and skip Step 1, starting directly at Step 2 (`geocloud.local.env`).

### 1. Create a Pure-Backend Runtime Bundle

Before deploying to another machine, configure and build Release with explicit `-CudaArchitectures` (not `native`), then run [package_geocloud.ps1](../scripts/package_geocloud.ps1). Multi-generation targets (including `90` PTX forward compatibility) are recommended:

~~~powershell
.\scripts\build.ps1 -ConfigureOnly -CudaArchitectures '75;86;89;90'
.\scripts\build.ps1 -BuildOnly -Target geocloud_server
.\scripts\package_geocloud.ps1 -Output 'D:\GeoCloudDeploy'
~~~

Common target GPU codes (semicolon-separated values such as `'86;89'` target multiple generations):

| `-CudaArchitectures` | Architecture | Common NVIDIA GPUs |
| --- | --- | --- |
| `'75'` | Turing | RTX 20 series, Tesla T4 |
| `'80'` | Ampere | A100 |
| `'86'` | Ampere | RTX 30 series, A10, A40 |
| `'89'` | Ada Lovelace | RTX 40 series, L4, L40 |
| `'90'` | Hopper | H100 |

The output bundle contains only the pure-backend runtime: `build\Release\` (`geocloud_server.exe` and required `.dll` files), `scripts\`, `runtime-data\` (PROJ/GDAL data), `licenses\`, and `geocloud.local.env.example` (excluding `web/`, `examples/`, `assets/`, and `docs/`).

### 2. Configure `geocloud.local.env` & Data Directory

Copy `geocloud.local.env.example` to `geocloud.local.env` in the runtime root. **All standard deployment settings (bind address, ports, resolution, FPS, data directory, CORS origins, `GEOCLOUD_CESIUM_ION_TOKEN`, and TURN relay) can be configured centrally in this file**, while explicit CLI arguments take precedence:

- **Common options** (uncomment in the template to enable): `GEOCLOUD_BIND_ADDRESS`, `GEOCLOUD_HTTP_PORT`, `GEOCLOUD_WS_PORT`, `GEOCLOUD_UDP_BASE`, `GEOCLOUD_RESOLUTION`, `GEOCLOUD_FPS`, `GEOCLOUD_CONTENT_ROOT`, `GEOCLOUD_CATALOG_FILE`, `GEOCLOUD_WEB_ROOT`, `GEOCLOUD_ALLOWED_ORIGIN` (comma-separated for multiple origins), and `GEOCLOUD_ALLOWED_ASSET_ORIGIN`.
- `GEOCLOUD_CESIUM_ION_TOKEN`: Required when using Cesium ion imagery, terrain, or 3D Tiles.
- **Self-hosted TURN relay** (for public NAT traversal; long-term secrets remain strictly on the server):
  - `GEOCLOUD_TURN_URLS` (for example `turn:<PUBLIC_IP>:3478?transport=udp,turn:<PUBLIC_IP>:3478?transport=tcp`)
  - `GEOCLOUD_TURN_SHARED_SECRET` (matching `static-auth-secret` in `coturn`)
- **Data layout**:
  - 3D Tiles: Place `tileset.json` and child tile subtrees under `ContentRoot`; see [agi-hq-offset.json](../assets/demo/agi-hq-offset.json) for a local height-offset wrapper example.
  - Vectors: Load GeoJSON (and SHP/GPKG when GDAL is enabled) through saved scenes; label fonts can be configured via `-FontPath` or `GEOCLOUD_FONT`.
  - Static models: a session resource with `kind: "model"` accepts a `.glb` / `.gltf` file inside `ContentRoot`, or a URL from an allowed origin (64 MiB download cap). The browser cannot hand an unchecked address to the renderer.

### 3. Startup Parameters & Firewall Ports

Once `geocloud.local.env` is configured, start the service with `.\scripts\run_geocloud.ps1`, or override parameters on the command line:

~~~powershell
.\scripts\run_geocloud.ps1 `
  -BindAddress 0.0.0.0 `
  -ContentRoot 'D:\GeoCloudData' `
  -CatalogFile 'D:\GeoCloudData\catalog.json' `
  -AllowedOrigin 'https://app.example.com' `
  -AllowedAssetOrigin 'https://data.example.com' `
  -Resolution 720p `
  -FPS 30
~~~

When ready, the console prints a `[部署摘要]` summary showing the active mode, URLs, TCP/UDP port ranges, allowed origins, Cesium ion status, and TURN status.

- `-BindAddress`: Defaults to `127.0.0.1`; set to `0.0.0.0` for remote access.
- `-WebRoot`: Optional directory for same-origin static hosting of your frontend `dist/`; when omitted, a packaged bundle serves `/api/*` and WebRTC only.
- `-AllowedOrigin`: Enables CORS calls to `/api/*` from your frontend origin; `-AllowedAssetOrigin`: Allows the server to fetch remote asset URLs (`scheme://host[:port]`).
- `-Resolution` / `-FPS` / `-Codec` (`auto`/`h264`/`h265`) / `-VideoBackend` (`auto`/`nvenc`/`amf`): Sets video caps, codec negotiation, and hardware encoding backend.
- `-DesktopPreview`: Opens a pre-encode local preview window for diagnostics.

**Default firewall & security-group ports to allow**:
- TCP `8080` (HTTP / REST API, configurable via `-HttpPort`)
- TCP `18081`, `18082` (WebSocket signaling, configurable via `-WsPort` / `-WsPortB`)
- UDP `41000–41199` (WebRTC media stream, configurable via `-UdpBase`)

> For public-internet production deployments, terminate HTTPS / WSS and access authentication in front of the service (reverse proxy), run it as a background Windows service (such as NSSM or Task Scheduler), and validate end-to-end WebRTC connectivity with TURN enabled.

### 4. Public Demo Without a Public IP: Caddy Same-Origin Proxy + Cloudflare Tunnel & TURN

When exposing a local workstation behind NAT through a single-port HTTPS tunnel (such as Cloudflare Tunnel), combine **same-origin WSS signaling** (aggregating `8080`, `18081`, and `18082` behind one local port with `X-GeoCloud-Signaling: same-origin`) with a **TURN relay**:

1. **One-time setup**:
   - Install `caddy` and `cloudflared` (for example, `scoop install caddy cloudflared`).
   - Configure self-hosted `coturn` credentials (`GEOCLOUD_TURN_URLS`, `GEOCLOUD_TURN_SHARED_SECRET`) and `TUNNEL_TOKEN=` in `geocloud.local.env` (gitignored so secrets stay local).
   - Use [scripts/Caddyfile.example](../scripts/Caddyfile.example) directly for default ports, or copy it to `.local-deps/Caddyfile` if you customize ports.
2. **After rebooting, start the 3 processes in separate terminals**:

~~~powershell
# 1. Start the GeoCloud service
.\scripts\run_geocloud.ps1

# 2. Start the local same-origin reverse proxy (127.0.0.1:8082 -> 8080, /ws/18081, /ws/18082)
caddy run --config scripts/Caddyfile.example --adapter caddyfile

# 3. Start the Cloudflare Tunnel (reads TUNNEL_TOKEN from geocloud.local.env, forwards to 127.0.0.1:8082)
.\scripts\run_tunnel.ps1
~~~

---

## REST API

The control plane is served under `/api`. Creating temporary globes and loading dynamic 3D Tiles do not require pre-registration; use the endpoints below (or `GeoCloudClient`) for persistent management:

### Sessions & Status
- `GET /api/engine/capabilities`: Reports supported capabilities and capacity limits.
- `GET /api/engine/status`, `GET /api/performance`: Reports worker status and session slot availability.
- `POST /api/sessions`: Requests a session (returns `202`; accepts `initialScene`, `wsPort`, and `profile` in `720p30`/`720p60`/`1080p30`/`1080p60`).
- `POST /api/sessions/status` / `POST /api/sessions/stop`: Queries or releases a session (requires `sessionId` and `token`).
- `GET /api/openapi.json`: Returns the OpenAPI specification snapshot.

### Persistent Datasets & Scenes
- `/api/datasets`, `/api/datasets/{id}`: Supports `GET`, `POST`, `PUT`, `DELETE` (`{ revision }` required).
  - Fields: `id` (`^[A-Za-z0-9][A-Za-z0-9._-]{0,79}$`), `kind` (`tileset`/`terrain`/`imagery`/`vector`), `path`/`url`/`assetId` (mutually exclusive), `name`, `credit`, `revision`.
  - `vector` uses local files inside `ContentRoot`; `tileset` accepts local JSON or HTTPS URLs; `terrain`/`imagery` accept HTTPS URLs or positive integer `assetId` values (URLs must not carry secret query parameters).
- `/api/scenes`, `/api/scenes/{id}`: Supports `GET`, `POST`, `PUT`, `DELETE`.
  - Fields: `id` (reserved `empty` cannot be overwritten), `mode` (`globe`), `camera` (optional `{ lon, lat, rangeM }`), `layers` (`{ id, datasetId, runtime? }`, at most 32 layers; Tileset, imagery, and vector may repeat, terrain stays a single source).
- Concurrency control: Updates and deletes require the current `revision`; stale revisions or deleting a dataset referenced by a scene returns `409`.

### Vector Import Proxy (Optional External Sidecar)
- `GET /api/vector-import/crs/presets`, `GET /api/vector-import/formats`: Proxy CRS presets and writable export formats from the configured sidecar (`GEOCLOUD_MAPGIS_SIDECAR_URL`).
- `POST /api/vector-import?sessionId=&token=`: `multipart/form-data` upload (up to 100 MiB); stores converted GeoJSON under `ContentRoot/_imports/` and registers temporary session resources.
- `GET /api/vector-import/{importId}/export?sessionId=&token=&driver=&ext=` & `DELETE /api/vector-import/{importId}`: Export or clean up an imported vector layer.

### Temporary Session Resources & Error Codes
- `POST /api/sessions/resources` (`{ sessionId, token, kind, options }`, where `kind` is `globe` or `tileset`) and `POST /api/sessions/resources/remove` (invoked automatically by the SDK).
- Status codes: `400` invalid input, `403` invalid token or disallowed origin, `404` record not found, `409` revision conflict / dataset in use / slots full, `413` payload over 1 MiB, `501` unimplemented capability (`/api/layers`, `/api/entities`, `/api/spatial/query`), `503` catalog unavailable.
- After editing [geocloud_api.py](../scripts/geocloud_api.py), regenerate and verify the snapshot with `python -B scripts/generate_openapi.py` and `--check`.

---

## C++ API & Extensions

For embedded engine integration, include [geocloud/sdk.hpp](../include/geocloud/sdk.hpp) and link against the `geocloud_engine` CMake target:
- Core classes: `Engine` (`initialize`, `start`, `stop`, `shutdown`), `Session`, `Scene` (`load`, `loadModel`, `loadTileset`, `unload`), `Camera` (`flyTo`, `orbit`).
- Compile-time plugins ([plugin.hpp](../include/geocloud/plugin.hpp)): Register `IPlugin` / `IDatasetProvider` via `GEOCLOUD_REGISTER_PLUGIN` (see [demo_dataset_provider.cpp](../src/plugins/demo_dataset_provider.cpp)); runtime DLL hot-loading is not used.
- Offline geospatial & effects modules: Includes CSV height grids, GDAL GeoTIFF, OGR SHP/GPKG, FreeType labels, GeographicLib/PROJ transforms, and Draco glTF; `RenderEffectsController` currently handles configuration and budgets only and is not yet rendered in the online pipeline.
