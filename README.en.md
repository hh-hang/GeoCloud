# GeoCloud

[中文](README.md) | English

**A server-side 3D geospatial cloud rendering framework.** The backend renders globes, global terrain, 3D Tiles, and vector entities on server GPUs using **Vulkan / VSG** and **Cesium Native**, encodes frames with **NVIDIA NVENC** or **AMD AMF**, and streams them over **WebRTC**. On the client, [`@geocloud/web`](https://www.npmjs.com/package/@geocloud/web) provides a lightweight **CesiumJS-inspired** TypeScript API—no WebGL engine or raw geospatial data downloads in the browser.

> [!NOTE]
> GeoCloud is currently in an early experimental and active development stage (`0.x`). The core cloud rendering pipeline and primary 3D capabilities are functional, making it well-suited for learning, technical exploration, and prototyping. APIs and configuration formats may still undergo breaking changes and are not yet recommended for mission-critical production use. Feedback and contributions are welcome.

```text
Vulkan / VSG + Cesium Native  ──▶  CUDA + NVENC (NVIDIA) / AMF (AMD)  ──▶  WebRTC  ──▶  @geocloud/web (Browser)
```

| Global Imagery | Global 3D Terrain |
| :---: | :---: |
| ![Globe](examples/screenshots/globe.jpg) | ![Terrain](examples/screenshots/terrain.jpg) |
| **3D Tiles** | **Vectors & 3D Entities** |
| ![3D Tiles](examples/screenshots/tileset.jpg) | ![GeoJSON & Entities](examples/screenshots/geojson.jpg) |

## Quick Start

### 1. Start the Backend Rendering Service

Requirements: **Windows x64**, a compatible NVIDIA or AMD GPU and driver, **Python 3**, and the **Microsoft Visual C++ x64 Redistributable**.

- **Prebuilt deployment (recommended)**: Download `GeoCloud-win-x64.zip` from **GitHub Releases**, extract it, copy `geocloud.local.env.example` to `geocloud.local.env` (e.g., set `GEOCLOUD_CESIUM_ION_TOKEN`), and run from the extracted folder:

  ~~~powershell
  .\scripts\run_geocloud.ps1
  ~~~

- **Source development & example workbench**: After building from source, run `.\scripts\run_geocloud.ps1` from the repository root and open http://127.0.0.1:8080/ . Running from the source repo mounts the example workbench; packaged Release zips exclude examples and demo assets and boot as a clean pure-backend service. See [Backend Architecture, Deployment & API](docs/BACKEND.en.md) for source builds and multi-architecture CUDA packaging.

### 2. Integrate in Your Frontend

Install [`@geocloud/web`](https://www.npmjs.com/package/@geocloud/web) in your web app and initialize `Viewer`:

~~~powershell
npm install @geocloud/web
~~~

~~~javascript
import { ImageryLayer, Terrain, Tileset3D, Viewer } from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080",
  baseLayer: ImageryLayer.fromWorldImagery(),
  terrain: Terrain.fromWorldTerrain(),
});
await viewer.init();

// Stream a 3D Tiles dataset (path relative to server ContentRoot) and fly to it
const tileset = await Tileset3D.fromPath("buildings/tileset.json");
await viewer.scene.primitives.add(tileset);
await viewer.flyTo(tileset);
~~~

Without `baseLayer` or `terrain`, `Viewer` initializes a clean white WGS84 globe and works completely offline.

## Capabilities & Boundaries

- **Dual-session GPU sharing**: Up to 2 independent globe scenes, cameras, and WebRTC connections per server (`MaxSessions` 1 or 2) sharing one Vulkan device; multi-GPU and cluster scheduling are not yet included.
- **Globe, imagery & terrain**: Supports initial and runtime multi-layer imagery management (`viewer.imageryLayers`: add, remove, reorder, alpha, visibility) and dynamic global terrain switching (`viewer.scene.setTerrain`), falling back cleanly to a white surface or WGS84 ellipsoid when external sources are unavailable.
- **3D Tiles, vectors & entities**: Mount, toggle, remove, and `flyTo` multiple `Tileset3D` layers per session; create and manage entities via `GeoJsonDataSource`, `CustomDataSource`, and `viewer.entities` (points, labels, polylines, polygons, extrusions, boxes, cylinders, ellipses/circles, ellipsoids, etc.) with frame-synchronized coordinate and object picking, isolated per session.
- **Sky, volumetric clouds & simulation clock**: `viewer.clock` drives astronomical sun/moon positions and lighting; volumetric clouds are enabled by default and tunable via `viewer.scene.clouds` (coverage, density, altitude, thickness, wind speed, ground shadows—see [Frontend Integration & SDK Guide](docs/FRONTEND.en.md)).
- **Encoding & networking**: NVIDIA NVENC and AMD AMF hardware encoding with automatic H.265 / H.264 negotiation, 720p / 1080p at 30 / 60 FPS caps, and optional TURN relay support.
- **Explicit boundaries**: Vertex editing, measurement workflows, restoring entities from saved scenes, client-side per-frame `CallbackProperty`, and custom WebGL shaders are intentionally unsupported (unsupported APIs throw `UnsupportedError`).

## Repository Layout

- `web/`: `@geocloud/web` browser SDK source, TypeScript declarations, unit tests, and single-file bundle.
- `examples/`: Interactive workbench and standalone HTML demos (excluded from pure-backend Release packages).
- `include/geocloud/`, `src/`: C++ engine SDK headers and Vulkan / VSG / CUDA / NVENC / AMF / Cesium Native backend.
- `scripts/`: Dependency setup, CMake build scripts, Python control plane, packaging, and OpenAPI tools.
- `assets/`: Demo fixtures used only by the example workbench and automated tests.
- `tests/`: REST API, runtime, browser E2E, and native C++ tests.
- `licenses/`: Third-party open-source notices and rendering paper attributions.

## Documentation

- [Frontend Integration & SDK Guide](docs/FRONTEND.en.md): `@geocloud/web` setup, Viewer / Scene / Camera / Entities APIs, events, and example workbench.
- [Backend Architecture, Deployment & API](docs/BACKEND.en.md): Process architecture, building from source, pure-backend packaging, configuration, REST API ([OpenAPI](docs/openapi.json)), and C++ SDK.
- [Third-Party Notices](licenses/THIRD_PARTY_NOTICES.md): Third-party component licenses and published rendering algorithm references.

## License & Notice

Licensed under the [MIT License](LICENSE). Third-party dependencies and demo datasets remain subject to their respective licenses and attribution notices.

GeoCloud is an independent open-source project and is not affiliated with, sponsored by, or endorsed by Cesium GS, Inc. Cesium® and CesiumJS are registered trademarks of Cesium GS, Inc., referenced here solely to describe the underlying open-source dependency (Cesium Native, Apache-2.0) and the API design style of the frontend SDK.
