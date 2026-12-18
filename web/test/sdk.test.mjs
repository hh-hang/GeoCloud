import test from "node:test";
import assert from "node:assert/strict";
import {
  CameraEventType,
  Cartesian2,
  Cartesian3,
  Cartographic,
  Clock,
  Clouds,
  Color,
  CustomDataSource,
  DEFAULT_CLOCK_ISO8601,
  Entity,
  EntityCollection,
  Fog,
  GeoJsonDataSource,
  GeoMath,
  HeadingPitchRange,
  Rectangle,
  ImageryLayer,
  JulianDate,
  KeyboardEventModifier,
  Moon,
  PostProcessStages,
  ScreenSpaceCameraController,
  SkyAtmosphere,
  SkyBox,
  Terrain,
  Tileset3D,
  UnsupportedError,
  Viewer,
} from "../dist/index.js";

test("core coordinate & value types align with WGS84 and radian conventions", () => {
  const c = Cartesian3.fromDegrees(112.94, 28.23, 500);
  const back = Cartographic.fromCartesian(c);
  assert.ok(GeoMath.equalsEpsilon(GeoMath.toDegrees(back.longitude), 112.94, 1e-9));
  assert.ok(GeoMath.equalsEpsilon(GeoMath.toDegrees(back.latitude), 28.23, 1e-9));
  assert.ok(GeoMath.equalsEpsilon(back.height, 500, 1e-5, 1e-5));

  const hpr = new HeadingPitchRange(GeoMath.toRadians(90), GeoMath.toRadians(-30), 1500);
  assert.ok(GeoMath.equalsEpsilon(hpr.heading, Math.PI / 2, 1e-12));
  assert.equal(hpr.range, 1500);

  const px = new Cartesian2(120, 240);
  assert.equal(px.x, 120);
  assert.equal(Color.fromCssColorString("#ff0000").red, 1);
  assert.deepEqual(ImageryLayer.fromWorldImagery().toGlobeSource(), { assetId: 2, credit: undefined });
  assert.deepEqual(Terrain.fromWorldTerrain().toGlobeSource(), { assetId: 1, credit: undefined });
});

test("unsupported surfaces throw UnsupportedError", async () => {
  const v = new Viewer(null, {
    baseLayer: ImageryLayer.fromWorldImagery(),
    terrain: Terrain.fromWorldTerrain(),
  });
  await assert.rejects(() => v.entities.add({}), { code: "InvalidArgument" });
  await assert.rejects(
    () => v.entities.add({ position: Cartesian3.fromDegrees(112.94, 28.23, 20), point: { pixelSize: 12, color: Color.RED } }),
    { code: "NotConnected" },
  );
  await assert.rejects(() => v.entities.add({
    position: Cartesian3.fromDegrees(112.94, 28.23),
    billboard: { image: "https://example.com/icon.png" },
  }), (e) => e instanceof UnsupportedError);
  await assert.rejects(() => v.entities.add({
    position: Cartesian3.fromDegrees(112.94, 28.23, 20),
    model: { url: "https://example.com/site.glb", runAnimations: true },
  }), (e) => e instanceof UnsupportedError);
  await assert.rejects(() => v.entities.add({
    position: Cartesian3.fromDegrees(112.94, 28.23, 20),
    model: { url: "https://example.com/site.glb", path: "site.glb" },
  }), { code: "InvalidArgument" });
  await assert.rejects(() => v.entities.add({
    position: Cartesian3.fromDegrees(112.94, 28.23, 20),
    model: { url: "https://example.com/site.glb" },
  }), { code: "NotConnected" });
  await assert.rejects(() => v.entities.add({
    rectangle: { coordinates: Rectangle.fromDegrees(112, 28, 113, 29), granularity: 1 },
  }), (e) => e instanceof UnsupportedError);
  await assert.rejects(() => v.entities.add({
    position: Cartesian3.fromDegrees(112.94, 28.23, 20),
    cylinder: { length: 10, topRadius: 0, bottomRadius: 0 },
  }), { code: "InvalidArgument" });
  await assert.rejects(() => v.entities.add({
    position: Cartesian3.fromDegrees(112.94, 28.23, 20),
    box: { dimensions: new Cartesian3(10, 20, 30) },
  }), { code: "NotConnected" });
  const custom = new CustomDataSource("devices");
  assert.equal(custom.entities.collectionId.startsWith("ds-"), true);
  await assert.rejects(() => v.dataSources.add(custom), { code: "NotConnected" });
  const clamped = await GeoJsonDataSource.load({ type: "FeatureCollection", features: [] }, { clampToGround: true });
  assert.equal(clamped.clampToGround, true);
  assert.equal(clamped.entities.length, 0);
});

test("3D Tiles, Imagery, Terrain & DataSource commands require a connected session", async () => {
  const viewer = new Viewer(null);
  const tileset = await Tileset3D.fromLayerId("buildings");
  const ionTileset = await Tileset3D.fromIonAssetId(96188);
  await assert.rejects(Tileset3D.fromIonAssetId(0), { code: "InvalidArgument" });
  await assert.rejects(viewer.scene.primitives.add(tileset), { code: "NotConnected" });
  await assert.rejects(viewer.scene.primitives.add(ionTileset), { code: "NotConnected" });
  await assert.rejects(tileset.setHeightOffset(-226), { code: "InvalidState" });
  await assert.rejects(tileset.setShow(false), { code: "InvalidState" });

  const layerDs = await GeoJsonDataSource.fromLayerId("features");
  const inlineDs = await GeoJsonDataSource.load({ type: "FeatureCollection", features: [] });
  const urlDs = await GeoJsonDataSource.load("https://data.example.com/zones.geojson");
  await assert.rejects(GeoJsonDataSource.load({ bad: true }), { code: "InvalidArgument" });
  await assert.rejects(viewer.dataSources.add(layerDs), { code: "NotConnected" });
  await assert.rejects(viewer.dataSources.add(inlineDs), { code: "NotConnected" });
  await assert.rejects(viewer.dataSources.add(urlDs), { code: "NotConnected" });

  await assert.rejects(viewer.imageryLayers.addImageryProvider(ImageryLayer.fromWorldImagery()), { code: "NotConnected" });
  await assert.rejects(viewer.imageryLayers.addImageryProvider({ assetId: 2 }), { code: "InvalidArgument" });
  await assert.rejects(viewer.scene.setTerrain(Terrain.fromWorldTerrain()), { code: "NotConnected" });
  await assert.rejects(viewer.resolveGlobeOptions({ baseLayer: true }), { code: "InvalidArgument" });
  await assert.rejects(viewer.resolveGlobeOptions({ baseLayer: { assetId: 2 } }), { code: "InvalidArgument" });
  await assert.rejects(viewer.resolveGlobeOptions({ terrain: true }), { code: "InvalidArgument" });
  await assert.rejects(viewer.resolveGlobeOptions({ terrain: { assetId: 1 } }), { code: "InvalidArgument" });
  assert.deepEqual(
    await viewer.resolveGlobeOptions({
      baseLayer: ImageryLayer.fromWorldImagery(),
      terrain: Terrain.fromWorldTerrain(),
    }),
    {
      baseLayer: { assetId: 2, credit: undefined },
      terrain: { assetId: 1, credit: undefined },
    },
  );
  assert.deepEqual(
    await viewer.resolveGlobeOptions({ baseLayer: false, terrain: Terrain.fromEllipsoid() }),
    { baseLayer: false, terrain: false },
  );
  await assert.rejects(
    viewer.camera.flyTo({ destination: Cartesian3.fromDegrees(-75.59, 40.03, 1400), duration: 1.5 }),
    { code: "NotConnected" },
  );
  await assert.rejects(
    viewer.camera.flyTo({ destination: Cartesian3.fromDegrees(-75.59, 40.03, 1400), duration: 40 }),
    { code: "InvalidArgument" },
  );
  await assert.rejects(
    viewer.camera.setView({ destination: Cartesian3.fromDegrees(-75.59, 40.03, 1400), duration: 1 }),
    (error) => error instanceof UnsupportedError,
  );
  await assert.rejects(
    viewer.camera.setView({ destination: Cartesian3.fromDegrees(-75.59, 40.03, 1400) }),
    { code: "NotConnected" },
  );
  await assert.rejects(viewer.flyTo(viewer.entities), { code: "Unavailable" });
  await assert.rejects(viewer.zoomTo(viewer.entities), { code: "Unavailable" });
  await assert.rejects(viewer.flyTo({}), (error) => error instanceof UnsupportedError);
  const localEntities = new EntityCollection("local");
  const point = Entity.fromServer(localEntities, {
    id: "pt",
    kind: "Point",
    position: { lon: 112.94, lat: 28.23, height: 20 },
  });
  await assert.rejects(viewer.flyTo(point), { code: "NotConnected" });
  await assert.rejects(viewer.zoomTo([point]), { code: "NotConnected" });
  await assert.rejects(
    viewer.scene.cartesianToCanvasCoordinates(new Cartesian3(Number.NaN, 0, 0)),
    { code: "InvalidArgument" },
  );
  await assert.rejects(
    viewer.scene.cartesianToCanvasCoordinates(Cartesian3.fromDegrees(112.94, 28.23, 0)),
    { code: "NotConnected" },
  );
  await viewer.camera.lookAt(Cartesian3.fromDegrees(112.94, 28.23, 0)).catch((err) => {
    assert.equal(err.code, "NotConnected");
  });
});

test("camera telemetry updates positionCartographic and fires cameraChanged", () => {
  const viewer = new Viewer(null);
  const events = [];
  const snapshots = [];
  viewer.on("cameraChanged", (payload) => events.push(payload));
  const detach = viewer.camera.changed.addEventListener((snap) => snapshots.push(snap));

  const eye = Cartesian3.fromDegrees(112.94, 28.23, 1500);
  viewer.camera.syncTelemetry({ eye: [eye.x, eye.y, eye.z], rangeM: 1500 });
  assert.equal(events.length, 1);
  assert.equal(snapshots.length, 1);
  assert.ok(GeoMath.equalsEpsilon(GeoMath.toDegrees(viewer.camera.positionCartographic.longitude), 112.94, 1e-8));
  assert.ok(GeoMath.equalsEpsilon(viewer.camera.positionCartographic.height, 1500, 1e-4, 1e-4));

  // Unchanged eye within epsilon does not re-emit cameraChanged
  viewer.camera.syncTelemetry({ eye: [eye.x, eye.y, eye.z], rangeM: 1500 });
  assert.equal(events.length, 1);
  detach();
});

test("connect requires wsPort+token", async () => {
  const v = new Viewer(null, {});
  await assert.rejects(() => v.connect(), /wsPort/);
});

test("signaling follows the page host and supports an explicit WSS endpoint", async () => {
  const savedLocation = Object.getOwnPropertyDescriptor(globalThis, "location");
  const savedWebSocket = Object.getOwnPropertyDescriptor(globalThis, "WebSocket");
  const attempted = [];
  Object.defineProperty(globalThis, "location", { configurable: true, value: new URL("http://192.0.2.10:8080/") });
  Object.defineProperty(globalThis, "WebSocket", { configurable: true, value: class {
    constructor(url) {
      attempted.push(url);
      queueMicrotask(() => this.onerror());
    }
    close() {}
  } });
  try {
    await assert.rejects(() => new Viewer(null, { wsPort: 18081, token: "test" }).connect(), /ws error/);
    await assert.rejects(() => new Viewer(null, { wsUrl: "wss://viewer.example/signal", token: "test" }).connect(), /ws error/);
    assert.deepEqual(attempted, ["ws://192.0.2.10:18081/", "wss://viewer.example/signal"]);
  } finally {
    if (savedLocation) Object.defineProperty(globalThis, "location", savedLocation);
    else delete globalThis.location;
    if (savedWebSocket) Object.defineProperty(globalThis, "WebSocket", savedWebSocket);
    else delete globalThis.WebSocket;
  }
});

test("viewer offers direct and authenticated relay candidates", async (t) => {
  const attempted = [];
  const globals = {
    location: new URL("https://viewer.example/"),
    WebSocket: class {
      constructor() {
        queueMicrotask(() => this.onopen());
        setImmediate(() => this.onmessage({
          data: JSON.stringify({ type: "session-hello", offerMode: "client" }),
        }));
      }
      send() {}
      close() {}
    },
    RTCPeerConnection: class {
      constructor(options) {
        attempted.push(options);
        throw new Error("peer configuration captured");
      }
    },
  };
  for (const [name, value] of Object.entries(globals)) {
    const saved = Object.getOwnPropertyDescriptor(globalThis, name);
    Object.defineProperty(globalThis, name, { configurable: true, value });
    t.after(() => {
      if (saved) Object.defineProperty(globalThis, name, saved);
      else delete globalThis[name];
    });
  }
  const viewer = new Viewer(null, {
    wsPort: 18081,
    token: "test",
    iceServers: [
      { urls: "turn:relay.example", username: "test", credential: "placeholder" },
      { urls: ["turns:relay.example", "stun:direct.example"] },
      { urls: "stuns:direct.example" },
    ],
  });
  try {
    await assert.rejects(viewer.connect(), /peer configuration captured/);
    assert.deepEqual(attempted, [{
      iceServers: [
        { urls: ["turn:relay.example"], username: "test", credential: "placeholder" },
        { urls: ["stun:direct.example"] },
        { urls: ["stuns:direct.example"] },
      ],
      iceTransportPolicy: "all",
    }]);
  } finally {
    await viewer.destroy();
  }
});

test("managed init selects the initial scene and releases its slot when signaling fails", async (t) => {
  const requests = [];
  const sockets = [];
  const lease = { sessionId: "session-a", token: "test", wsPort: 18081, sceneId: "terrain" };
  const globals = {
    location: new URL("https://viewer.example/"),
    async fetch(url, options) {
      requests.push({ path: url.pathname, body: options.body && JSON.parse(options.body) });
      if (url.pathname === "/api/network") {
        return Response.json({}, { headers: { "X-GeoCloud-Signaling": "same-origin" } });
      }
      return Response.json(url.pathname === "/api/sessions" ? lease : {});
    },
    WebSocket: class {
      constructor(url) {
        sockets.push(url);
        queueMicrotask(() => this.onerror());
      }

      close() {}
    },
  };
  for (const [name, value] of Object.entries(globals)) {
    const saved = Object.getOwnPropertyDescriptor(globalThis, name);
    Object.defineProperty(globalThis, name, { configurable: true, value });
    t.after(() => {
      if (saved) Object.defineProperty(globalThis, name, saved);
      else delete globalThis[name];
    });
  }

  const viewer = new Viewer(null, { initialScene: "terrain" });
  assert.deepEqual(requests, []);
  const init = viewer.init();
  assert.equal(viewer.init(), init);
  await assert.rejects(init, /ws error/);
  assert.deepEqual(sockets, ["wss://viewer.example/ws/18081"]);
  assert.deepEqual(requests, [
    { path: "/api/network", body: undefined },
    { path: "/api/sessions", body: { initialScene: "terrain" } },
    { path: "/api/sessions/stop", body: { sessionId: "session-a", token: "test" } },
  ]);
  assert.equal(viewer.session, null);
  await viewer.destroy();
  await assert.rejects(viewer.init(), { code: "InvalidState" });
  assert.equal(requests.length, 3);
});

test("ScreenSpaceCameraController exposes CesiumJS defaults, custom bindings, and payload serialization", () => {
  const viewer = new Viewer(null);
  const controller = viewer.scene.screenSpaceCameraController;
  assert.ok(controller instanceof ScreenSpaceCameraController);

  // Default bindings match CesiumJS 3D globe mode
  assert.equal(controller.resolveAction(CameraEventType.LEFT_DRAG, null), "rotate");
  assert.equal(controller.resolveAction(CameraEventType.RIGHT_DRAG, null), "zoom");
  assert.equal(controller.resolveAction(CameraEventType.WHEEL, null), "zoom");
  assert.equal(controller.resolveAction(CameraEventType.MIDDLE_DRAG, null), "tilt");
  assert.equal(controller.resolveAction(CameraEventType.LEFT_DRAG, KeyboardEventModifier.CTRL), "tilt");
  assert.equal(controller.resolveAction(CameraEventType.RIGHT_DRAG, KeyboardEventModifier.CTRL), "tilt");
  assert.equal(controller.resolveAction(CameraEventType.LEFT_DRAG, KeyboardEventModifier.SHIFT), "look");

  // Feature toggles and rebinding
  controller.enableRotate = false;
  assert.equal(controller.resolveAction(CameraEventType.LEFT_DRAG, null), null);
  controller.enableRotate = true;
  controller.rotateEventTypes = CameraEventType.RIGHT_DRAG;
  controller.zoomEventTypes = [CameraEventType.WHEEL, { eventType: CameraEventType.LEFT_DRAG, modifier: KeyboardEventModifier.ALT }];
  assert.equal(controller.resolveAction(CameraEventType.RIGHT_DRAG, null), "rotate");
  assert.equal(controller.resolveAction(CameraEventType.LEFT_DRAG, KeyboardEventModifier.ALT), "zoom");

  // enableInputs overrides all actions
  controller.enableInputs = false;
  assert.equal(controller.resolveAction(CameraEventType.RIGHT_DRAG, null), null);
  assert.equal(controller.resolveAction(CameraEventType.WHEEL, null), null);
  controller.enableInputs = true;

  // Parameter validation & config payload
  assert.throws(() => { controller.inertiaSpin = 1.2; }, { code: "InvalidArgument" });
  assert.throws(() => { controller.minimumZoomDistance = -1; }, { code: "InvalidArgument" });
  controller.inertiaSpin = 0.75;
  controller.inertiaZoom = 0.6;
  controller.minimumZoomDistance = 25;
  controller.maximumZoomDistance = 500000;
  controller.enableCollisionDetection = false;
  assert.deepEqual(controller.toConfigPayload(), {
    enableInputs: true,
    enableCollisionDetection: false,
    inertiaSpin: 0.75,
    inertiaZoom: 0.6,
    minimumZoomDistance: 25,
    maximumZoomDistance: 500000,
    minimumCollisionTerrainHeight: 15000,
    minimumTrackBallHeight: 7500000,
    maximumMovementRatio: 0.1,
    zoomFactor: 5,
  });
});

test("Scene exposes CesiumJS SkyBox, SkyAtmosphere, Moon, Fog, Clock, and Globe atmosphere settings", () => {
  const viewer = new Viewer(null);
  assert.ok(viewer.scene.skyBox instanceof SkyBox);
  assert.ok(viewer.scene.skyAtmosphere instanceof SkyAtmosphere);
  assert.ok(viewer.scene.moon instanceof Moon);
  assert.ok(viewer.scene.clouds instanceof Clouds);
  assert.ok(viewer.scene.postProcessStages instanceof PostProcessStages);
  assert.ok(viewer.scene.fog instanceof Fog);
  assert.ok(viewer.clock instanceof Clock);
  const defaultSec = JulianDate.fromIso8601(DEFAULT_CLOCK_ISO8601).toUnixSeconds();
  assert.deepEqual(viewer.scene.toEnvironmentPayload(), {
    globeShow: true,
    skyBoxShow: true,
    skyAtmosphereShow: true,
    groundAtmosphereShow: true,
    enableLighting: true,
    shadowsEnabled: false,
    moonShow: true,
    fogEnabled: true,
    fogDensity: 0.0006,
    heightFogDensity: 0.00018,
    heightFogFalloff: 0.0012,
    heightFogBaseHeight: 0,
    heightFogMaxOpacity: 0.62,
    atmosphereLightIntensity: 50,
    hueShift: 0,
    saturationShift: 0,
    brightnessShift: 0,
    bloomEnabled: true,
    bloomIntensity: 1,
    lightShaftsEnabled: true,
    lightShaftsIntensity: 0.65,
    lensFlareEnabled: true,
    lensFlareIntensity: 0.55,
    autoExposureEnabled: true,
    exposureBias: 0,
    minExposure: 0.55,
    maxExposure: 1.35,
    cloudsShow: true,
    cloudCoverage: 0.36,
    cloudDensity: 1,
    cloudAltitude: 2200,
    cloudThickness: 3600,
    cloudWindSpeed: 18,
    cloudShadowStrength: 0.45,
    clockTimeSec: defaultSec,
    clockMultiplier: 1,
    clockShouldAnimate: false,
  });

  assert.throws(() => new SkyBox({ sources: { positiveX: "px.jpg" } }), (e) => e instanceof UnsupportedError);
  assert.throws(() => viewer.scene.postProcessStages.add({}), (e) => e instanceof UnsupportedError);
  assert.throws(() => { viewer.scene.skyAtmosphere.hueShift = 2; }, { code: "InvalidArgument" });
  assert.throws(() => { viewer.scene.fog.density = -0.1; }, { code: "InvalidArgument" });
  assert.throws(() => { viewer.scene.fog.heightFogMaxOpacity = 1.5; }, { code: "InvalidArgument" });
  assert.throws(() => { viewer.scene.postProcessStages.lightShafts.intensity = 5; }, { code: "InvalidArgument" });
  assert.throws(() => { viewer.scene.postProcessStages.autoExposure.exposureBias = 9; }, { code: "InvalidArgument" });
  assert.throws(() => { viewer.scene.clouds.coverage = 2; }, { code: "InvalidArgument" });

  // JulianDate ISO / Date / addSeconds round-trip
  const t0 = JulianDate.fromIso8601("2026-06-21T04:00:00.000Z");
  const t1 = JulianDate.addSeconds(t0, 3600);
  assert.equal(t1.toIso8601(), "2026-06-21T05:00:00.000Z");
  assert.equal(JulianDate.secondsDifference(t1, t0), 3600);

  viewer.scene.skyBox.show = false;
  viewer.scene.moon.show = false;
  viewer.scene.globe.enableLighting = false;
  viewer.shadows = true;
  viewer.scene.skyAtmosphere = new SkyAtmosphere({
    show: true,
    atmosphereLightIntensity: 80,
    hueShift: 0.2,
    saturationShift: -0.1,
    brightnessShift: 0.15,
  });
  viewer.scene.fog.enabled = false;
  viewer.scene.fog.density = 0.0012;
  viewer.scene.fog.heightFogDensity = 0.0004;
  viewer.scene.fog.heightFogFalloff = 0.002;
  viewer.scene.fog.heightFogBaseHeight = 250;
  viewer.scene.fog.heightFogMaxOpacity = 0.75;
  viewer.scene.globe.showGroundAtmosphere = false;
  viewer.scene.postProcessStages.bloom.intensity = 1.4;
  viewer.scene.postProcessStages.lightShafts.enabled = false;
  viewer.scene.postProcessStages.lensFlare.intensity = 0.8;
  viewer.scene.postProcessStages.autoExposure.enabled = false;
  viewer.scene.postProcessStages.autoExposure.exposureBias = 0.5;
  viewer.scene.clouds.show = false;
  viewer.scene.clouds.coverage = 0.72;
  viewer.scene.clouds.density = 1.35;
  viewer.scene.clouds.altitude = 3000;
  viewer.scene.clouds.thickness = 4500;
  viewer.scene.clouds.windSpeed = 30;
  viewer.scene.clouds.shadowStrength = 0.6;
  viewer.clock.currentTime = t0;
  viewer.clock.multiplier = 1800;
  viewer.clock.shouldAnimate = true;

  assert.deepEqual(viewer.scene.toEnvironmentPayload(), {
    globeShow: true,
    skyBoxShow: false,
    skyAtmosphereShow: true,
    groundAtmosphereShow: false,
    enableLighting: false,
    shadowsEnabled: true,
    moonShow: false,
    fogEnabled: false,
    fogDensity: 0.0012,
    heightFogDensity: 0.0004,
    heightFogFalloff: 0.002,
    heightFogBaseHeight: 250,
    heightFogMaxOpacity: 0.75,
    atmosphereLightIntensity: 80,
    hueShift: 0.2,
    saturationShift: -0.1,
    brightnessShift: 0.15,
    bloomEnabled: true,
    bloomIntensity: 1.4,
    lightShaftsEnabled: false,
    lightShaftsIntensity: 0.65,
    lensFlareEnabled: true,
    lensFlareIntensity: 0.8,
    autoExposureEnabled: false,
    exposureBias: 0.5,
    minExposure: 0.55,
    maxExposure: 1.35,
    cloudsShow: false,
    cloudCoverage: 0.72,
    cloudDensity: 1.35,
    cloudAltitude: 3000,
    cloudThickness: 4500,
    cloudWindSpeed: 30,
    cloudShadowStrength: 0.6,
    clockTimeSec: t0.toUnixSeconds(),
    clockMultiplier: 1800,
    clockShouldAnimate: true,
  });

  viewer.scene.globe.show = false;
  assert.equal(viewer.scene.globe.show, false);
  assert.equal(viewer.scene.toEnvironmentPayload().globeShow, false);
  viewer.scene.skyAtmosphere = undefined;
  assert.equal(viewer.scene.toEnvironmentPayload().skyAtmosphereShow, false);
});
