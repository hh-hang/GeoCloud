# Frontend Integration & SDK Guide

[中文](FRONTEND.md) | English

This guide covers installing and using `@geocloud/web` in your application, as well as running the example workbench included in the source repository. For backend startup, data preparation, and server deployment, see [Backend Architecture, Deployment & API](BACKEND.en.md).

`@geocloud/web` follows a CesiumJS-inspired class hierarchy and calling style (using trademark-neutral names such as `Tileset3D` and `GeoMath`; this is an independent cloud-rendering implementation and is not affiliated with or endorsed by Cesium GS).

---

## Installation & Initialization

Install in your frontend project (or point directly to a local `../GeoCloud/web` directory when debugging from source):

~~~powershell
npm install @geocloud/web
~~~

Provide a container element with an explicit height in your page:

~~~html
<div id="map" style="height: 600px"></div>
~~~

~~~javascript
import { Viewer } from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080",
});
await viewer.init();
~~~

`new Viewer(container, options)` accepts a DOM element, an element ID, or `null` (typically used with your own `videoElement`). **Constructing `Viewer` alone does not acquire a video session; `await viewer.init()` establishes signaling/WebRTC and creates the globe.**

### Key Constructor Options

- `httpBase`: GeoCloud backend base URL; defaults to the current page origin when omitted. For cross-origin pages, configure the backend with `-BindAddress 0.0.0.0` and `-AllowedOrigin`.
- `globe`: Defaults to `true` (creates a globe); set to `false` to keep a blank view and call `viewer.scene.createGlobe()` later.
- `baseLayer`: Accepts an `ImageryLayer` instance (`ImageryLayer.fromWorldImagery()`, `fromIonAssetId()`, `fromUrl()`), `Promise<ImageryLayer>`, or `false` to disable base imagery.
- `terrain`: Accepts a `Terrain` instance (`Terrain.fromWorldTerrain()`, `fromIonAssetId()`, `fromUrl()`, `fromEllipsoid()`) or `Promise<Terrain>`.
- `initialScene`: Saved scene ID to load on startup.
- `videoElement`: Custom `<video>` element provided by your application.

### Lifecycle

- `await viewer.init()`: Acquires a managed session, sets up WebSocket signaling and the WebRTC connection, and loads the initial globe or scene (or await `viewer.readyPromise`).
- `await viewer.destroy()`: Closes the connection, releases the server slot, and cleans up temporary session resources. Always call this on unmount; repeated calls are safe no-ops.
- `viewer.session`: Copy of the active session descriptor (`sessionId`, `token`, `wsPort`, `sceneId`, `sceneSharing`).

> When developing locally against the source repository, same-origin HTML pages can also import `/web/dist/index.js` directly from the server.

---

## Imagery & Terrain

The base globe works without external imagery. Following standard CesiumJS conventions, configure `baseLayer` and `terrain` via `ImageryLayer` and `Terrain` factory methods (pass `baseLayer: false` to omit base imagery):

~~~javascript
import { ImageryLayer, Terrain, Viewer } from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080",
  baseLayer: ImageryLayer.fromWorldImagery(), // or ImageryLayer.fromUrl(...) / ImageryLayer.fromIonAssetId(2)
  terrain: Terrain.fromWorldTerrain(),        // or Terrain.fromUrl(...) / Terrain.fromEllipsoid()
});
await viewer.init();
~~~

- Configure the Cesium ion token on the server via `GEOCLOUD_CESIUM_ION_TOKEN` in `geocloud.local.env`. If imagery is unavailable, the globe renders a white surface; if terrain is unavailable, it falls back to the WGS84 ellipsoid.
- URL imagery uses tile templates with TMS `y` numbering by default; URL terrain supports quantized-mesh `layer.json`.
- Pass custom attribution via `credit` and listen for `viewer.on("imageryCredit", ...)` to render attribution in your UI.
- `viewer.imageryLayers`: Supports `await viewer.imageryLayers.refresh()`, `await viewer.imageryLayers.add(ImageryLayer.fromUrl(...))` / `addImageryProvider(...)`, `remove(layer)`, `layer.setAlpha(opacity)`, `layer.setShow(visible)`, `raise(layer)`, and `lower(layer)`.
- Runtime terrain can be switched dynamically via `await viewer.scene.setTerrain(Terrain.fromWorldTerrain())` (or `fromIonAssetId`, `fromUrl`, or `fromEllipsoid`).

---

## Core Value Types & Coordinate Utilities

`@geocloud/web` includes zero-dependency value types using CesiumJS radian/metre conventions:

- `Cartesian3`: `Cartesian3.fromDegrees(lon, lat, height = 0)`, `fromRadians(...)`, `fromCartographic(...)`, `toCartographic(...)`, `distance(a, b)`
- `Cartographic`: `Cartographic.fromDegrees(lon, lat, height = 0)`, `fromCartesian(...)` (`longitude` and `latitude` in radians)
- `Cartesian2`: Screen pixel coordinates `new Cartesian2(x, y)`
- `HeadingPitchRange` / `HeadingPitchRoll`: Local orientation and orbit range
- `GeoMath`: `toRadians(deg)`, `toDegrees(rad)`, `clamp(...)`, `equalsEpsilon(...)`
- `Color`: `Color.fromCssColorString(...)`, `Color.WHITE`, etc.

---

## Globe, 3D Tiles & Data Sources

### Scene & Coordinate Picking (`viewer.scene`)

- `viewer.scene.globe`: Globe state object. `globe.show` defaults to `true`; set it to `false` to hide the globe surface (ellipsoid, terrain, and imagery) while keeping mounted 3D Tiles. `globe.showGroundAtmosphere` toggles ground atmosphere / aerial perspective. `globe.enableLighting` defaults to `true` for physical Sun/Sky/Moon day-night lighting, or set it to `false` for flat all-around GIS daylight.
- `viewer.shadows` (and `viewer.scene.shadows`): Boolean toggle (default `false`) enabling server-side 3-cascade solar soft shadows near the surface (automatically paused in high orbit).
- `viewer.scene.skyBox`: `SkyBox` instance with `show` to toggle the procedural starfield and galactic plane star clusters; custom 6-face `sources` throw `UnsupportedError`.
- `viewer.scene.skyAtmosphere`: `SkyAtmosphere` instance with `show`, `atmosphereLightIntensity`, `hueShift`, `saturationShift`, and `brightnessShift` synced live to the GPU HG-Draine atmospheric scattering pass.
- `viewer.scene.moon`: `Moon` instance with `show` to toggle the physically phased lunar disc.
- `viewer.scene.clouds` is enabled by default. Set `coverage` and `density` to control cloud cover and density, `altitude` and `thickness` for the cumulus base altitude and layer thickness in meters, and `shadowStrength` for ground shadows. Set `viewer.clock.shouldAnimate = true` to move clouds and shadows with simulation time. `windSpeed` sets the speed at the equator in meters per second. Clouds and shadows begin fading at a camera altitude of about 35 km and disappear at about 90 km.

The default `coverage` is `0.36`, selected for a fair-weather appearance with scattered clouds. `coverage` adjusts the original procedural threshold and is not a calibrated percentage of the sky. Cumulus shape and lighting stay as they were. Cloud amount is no longer shifted by latitude, land and ocean, or thousand-kilometer clear and cloudy regions. A fixed `viewer.clock.currentTime` freezes weather. Advancing it drives advection and gradual evolution. `windSpeed = 0` stops wind advection only. Clouds do not represent observed weather at a location.
- `viewer.scene.fog`: `Fog` instance with `enabled`, `density`, and exponential height fog controls (`heightFogDensity`, `heightFogFalloff`, `heightFogBaseHeight`, `heightFogMaxOpacity`).
- `viewer.scene.postProcessStages`: `PostProcessStages` instance exposing built-in `bloom`, `lightShafts` (God Rays), `lensFlare` (6-point diffraction starburst & subtle ghosts), and `autoExposure` (HDR log-luminance eye adaptation & `exposureBias`); custom GLSL `add(...)` stages throw `UnsupportedError`.
- `viewer.clock`: `Clock` instance (paired with `JulianDate`) with `currentTime`, `multiplier`, and `shouldAnimate` driving live ephemeris Sun/Moon directions and sidereal starfield rotation.
- `viewer.scene.createGlobe(options?)`: Returns `Promise<SceneResource>` and creates a temporary globe in the current session (`options` accepts `baseLayer` and `terrain`).
- `viewer.scene.clear()`: Switches to a blank view.
- `viewer.scene.select(sceneId)`: Loads a saved scene; in independent session mode, reuses the existing video stream and returns `{ activeId, sceneReplaced, ... }`.
- `await viewer.scene.pick(new Cartesian2(x, y))`: Sends a coordinate pick request at pixel position `(x, y)` and resolves with `{ kind, longitude, latitude, longitudeDeg, latitudeDeg, height, cartographic, cartesian, presentedFrameId }` or `undefined` if nothing was hit (also emits `picked`).

### Dynamic 3D Tiles (`Tileset3D` + `viewer.scene.primitives`)

Create a `Tileset3D` via static async factory (`fromPath` relative to server `ContentRoot`, `fromUrl` requiring `-AllowedAssetOrigin`, `fromIonAssetId` using server `GEOCLOUD_CESIUM_ION_TOKEN`, or `fromLayerId` for registered runtime scene layers) and add it to `viewer.scene.primitives`:

~~~javascript
import { Tileset3D } from "@geocloud/web";

const tileset = await Tileset3D.fromPath("buildings/tileset.json");
await viewer.scene.primitives.add(tileset);
await viewer.flyTo(tileset); // Focus using the server bounding sphere; the Promise settles when the flight ends
await viewer.zoomTo(device); // Instantly frame an entity, entity array, collection, or data source

// Toggle visibility or adjust anchored height offset (metres)
await tileset.setShow(false);
await tileset.setShow(true);
// await tileset.setHeightOffset(-220);

// Remove the tileset while keeping the globe
await viewer.scene.primitives.remove(tileset);
~~~

### Vector Data Sources (`GeoJsonDataSource` + `viewer.dataSources`)

Load dynamic vector sources via `GeoJsonDataSource.load(urlOrGeoJson)` (enabled asset URL or inline GeoJSON object), `fromPath(path)` (server `ContentRoot` vector file), or `fromLayerId(layerId)` (registered saved-scene layer), then manage lifecycle and visibility via `viewer.dataSources`:

~~~javascript
import { GeoJsonDataSource } from "@geocloud/web";

const ds = await GeoJsonDataSource.load({
  type: "FeatureCollection",
  features: [/* ... */],
});
await viewer.dataSources.add(ds);
await ds.setShow(false);
await viewer.dataSources.remove(ds); // remove(ds, true) or ds.destroy() releases server resources
~~~

### Boundaries & Unsupported APIs

- A video session can mount multiple dynamic 3D Tiles at once. Mounting the same source twice returns `tileset-already-active`. Terrain stays a single active source.
- Switching or clearing scenes invalidates active `Tileset3D`, `ImageryLayer`, and `GeoJsonDataSource` handles (`isDestroyed()` becomes `true`).
- `entities.add` creates points, labels, polylines, polygons, and static glTF/GLB models with position, orientation, and scale. `model: { url }` or `{ path }` is registered as a session resource first; the DataChannel carries only the resource id. `runAnimations` is rejected. Picking selects the model anchor, not a triangle. Rectangles, circles/ellipses, extruded polygons, boxes, cylinders/cones, and ellipsoids share color, outline, and height mode. Rectangle coordinates are radians (`Rectangle.fromDegrees`). In absolute mode `extrudedHeight` is the top ellipsoid height; when clamped to ground it is the thickness above the base. Box, cylinder, and ellipsoid picking uses the projected bounding radius, not triangles. Unimplemented options such as `granularity` are rejected. `GeoJsonDataSource.load` / `fromPath` places GeoJSON features in that data source's `entities`. `clampToGround: true` samples the session terrain and returns `height-unavailable` when no height exists. `point.pixelSize` and polyline or outline widths without a unit stay constant in screen pixels while zooming. `widthUnit` or `outlineWidthUnit` set to `"metres"` keeps a world-space width.
- An entity command resolves at `phase: "ready"` after the node is in the scene graph. `presented: false` means the video frame is not claimed. `camera.flyTo` resolves `true` when the flight ends and `false` when a newer camera command or user input cancels it. Omitting `duration`, or passing 0, applies the pose immediately.
- `scene.pick` keeps its coordinate fields and adds `object` (entity id, collection, properties, and `presentedFrameId`). An expired frame fails instead of substituting a newer camera.
- Polygon picking is planar in longitude/latitude. Antimeridian-crossing lines and polygons are rejected, as are vertices beyond 85 degrees latitude. `billboard.image` is not available.

---

## Camera & Screen Interaction

### Camera (`viewer.camera`)

- `await viewer.camera.flyTo({ destination, orientation?, duration? })`: The destination is the point being viewed, as a `Cartesian3` or `Cartographic`. A positive ellipsoid height is the viewing range, and the target height stays on the surface. `duration` is 0 to 30 seconds; omit it or pass 0 to move immediately. The result is `true` when the flight finishes and `false` when it is cancelled.
- `await viewer.flyTo(target, { offset?, duration? })` / `await viewer.zoomTo(target, { offset? })`: The target may be an entity, an array of entities, an `EntityCollection`, a `GeoJsonDataSource`, a `CustomDataSource`, or a `Tileset3D`. `zoomTo` moves immediately. A model uses its anchor and scale for the range, not the mesh bounds.
- `await viewer.camera.setView({ destination, orientation? })`: Sets the camera view immediately. A `duration` is rejected.
- `await viewer.camera.lookAt(targetCartesian3, new HeadingPitchRange(heading, pitch, range))`: Focuses a target point with an orbit offset. The promise resolves after the pose is applied.
- `viewer.camera.position` / `viewer.camera.positionCartographic`: Live pose synced from server telemetry (`undefined` before first frame), firing `viewer.camera.changed` and `viewer.on("cameraChanged", ...)`.
- `camera.orbit(dYaw, dPitch)` / `camera.zoom(factor)` / `camera.pan(eastM, northM)`: Relative orbit, zoom, and pan controls.
- `await viewer.scene.cartesianToCanvasCoordinates(cartesian, presentedFrameId?)`: Projects a world position to pixels on the video element for that presented frame. The latest presented frame is used when the id is omitted. An unknown frame, or a point behind that frame's camera, fails instead of using a newer camera.
- Promises from `flyTo`, `setView`, `lookAt`, and `zoomTo` mean the pose was applied, or that an animated flight finished or was cancelled. `orbit`, `zoom`, and `pan` still resolve when the command is sent. None of these claim that a new video frame has been presented.

### Screen Space Camera Controller & Events (`ScreenSpaceCameraController`)

- Interactive navigation is configured through `viewer.scene.screenSpaceCameraController`, matching CesiumJS 3D globe defaults:
  - **Left drag**: Rotate/spin the globe (1:1 surface point lock under cursor)
  - **Right drag / Wheel / Pinch**: Zoom toward the picked cursor point
  - **Middle drag / Ctrl + Left or Right drag / Two-finger tilt**: Orbit and tilt around the picked ground pivot
  - **Shift + Left drag**: Free-look around the camera origin
- Customize switches (`enableInputs`, `enableRotate`, `enableZoom`, `enableTilt`, `enableLook`, `enableCollisionDetection`), inertia (`inertiaSpin`, `inertiaZoom`), distance bounds (`minimumZoomDistance`, `maximumZoomDistance`, `minimumCollisionTerrainHeight`), and bindings via `CameraEventType` and `KeyboardEventModifier`:

~~~javascript
import { CameraEventType } from "@geocloud/web";

const controller = viewer.scene.screenSpaceCameraController;
controller.rotateEventTypes = CameraEventType.RIGHT_DRAG;
controller.minimumZoomDistance = 50;
controller.inertiaSpin = 0.85;
~~~

- Use `ScreenSpaceEventHandler(viewer.scene.canvas)` to subscribe to `LEFT_CLICK`, `LEFT_DOUBLE_CLICK`, `RIGHT_CLICK`, `MOUSE_MOVE`, etc., and feed `position: Cartesian2` directly into `viewer.scene.pick(position)`:

~~~javascript
import { ScreenSpaceEventHandler, ScreenSpaceEventType } from "@geocloud/web";

const handler = new ScreenSpaceEventHandler(viewer.scene.canvas);
handler.setInputAction(async ({ position }) => {
  const picked = await viewer.scene.pick(position);
  if (picked) console.log(picked.longitudeDeg, picked.latitudeDeg, picked.height);
}, ScreenSpaceEventType.LEFT_CLICK);
~~~

---

## Events & Direct Connection

Subscribe with `viewer.on(name, callback)` and unsubscribe with `viewer.off(name, callback)`:

- `connected`: `{ sessionId }`
- `disconnected`: `{ reason }`
- `framePresented`: `{ presentedFrameId }`
- `cameraChanged`: `{ position, longitudeDeg, latitudeDeg, height, rangeM }`
- `picked`: Raw picking result payload
- `layerChanged`: Layer action outcome or catalog list
- `qualityChanged`: Video quality state
- `imageryCredit`: Imagery attribution update
- `performanceUpdated`: Rendering telemetry
- `error`: `{ error }`

> Note: `layerAdded` and `layerRemoved` are not emitted as standalone runtime events and should not be relied upon.

Most apps use `init()` for managed session lifecycle. If you already hold a signaling port/URL and token, configure `wsPort` (or `wsUrl`) and `token` and call `viewer.connect()` (accepts optional `sessionId` and `iceServers`; direct connection mode does not expose managed temporary resource APIs).

---

## Persistence Client (`GeoCloudClient`)

To register reusable datasets and saved scenes in the backend `CatalogFile`, use `GeoCloudClient` (`new GeoCloudClient({ httpBase? })` performs no I/O on construction; see [REST API](BACKEND.en.md#rest-api) for field rules and conflict handling):

- `datasets.list / get / register / save / remove`
- `scenes.list / get / create / save / remove`

~~~javascript
import { GeoCloudClient, Viewer } from "@geocloud/web";

const client = new GeoCloudClient({ httpBase: "http://127.0.0.1:8080" });
await client.datasets.register({ id: "city-tiles", kind: "tileset", path: "buildings/tileset.json" });
await client.scenes.create({
  id: "city",
  mode: "globe",
  layers: [{ id: "buildings", datasetId: "city-tiles", runtime: true }],
});

const viewer = new Viewer("map", { httpBase: "http://127.0.0.1:8080", initialScene: "city" });
await viewer.init();
~~~

---

## Example Workbench (Source Repository)

Start `.\scripts\run_geocloud.ps1` from the repository root and open `http://127.0.0.1:8080/` to access the interactive example workbench.

The upper-right “Environment” group toggles sky atmosphere, ground atmosphere, volumetric clouds, lighting, and sun shadows. The first four default to on, and sun shadows default to off. The controls disable while disconnected and write the current selection back to the session on reconnect.

The upper-right “Time · UTC+0” group controls simulation through `viewer.clock`. It provides date and time inputs, a daily slider, play/pause, 1×–3600× speed presets, and return to now, with no timezone selector. Seeking or editing date/time pauses playback. Playback rolls over to the next date at midnight. Return to now selects the current UTC instant and pauses. Example switches pause playback, disconnection disables controls, and reconnecting adopts the new session clock. The group is collapsible and uses a compact layout on mobile.

Each example is a self-contained HTML page (styles + inline `<script type="module">`) and can also be opened directly (for example `http://127.0.0.1:8080/tileset.html`):

| Example | Source |
| --- | --- |
| Cesium Imagery Globe | [globe.html](../examples/globe.html) |
| Global Terrain | [terrain.html](../examples/terrain.html) |
| 3D Tiles | [tileset.html](../examples/tileset.html) |
| GeoJSON & Labels | [geojson.html](../examples/geojson.html) |

> If you run an external MapGIS / GDAL vector conversion sidecar (`GEOCLOUD_MAPGIS_SIDECAR_URL`, default `http://127.0.0.1:5055`), open the standalone page [vector-import.html](../examples/vector-import.html) for upload preview and export.

Use `-Example globe` to pick the initial example and append `?fit=1` for a frameless stream view. [scenes.json](../examples/config/scenes.json) · [datasets.json](../examples/config/datasets.json)
