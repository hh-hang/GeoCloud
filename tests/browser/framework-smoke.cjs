const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { createRequire } = require("node:module");

const webRoot = path.resolve(__dirname, "../../web");
const { chromium } = createRequire(path.join(webRoot, "package.json"))("playwright");
const base = process.env.GEOCLOUD_TEST_URL || "http://127.0.0.1:8094";
const key = "smoke-" + Date.now();
const vectorPath = process.env.GEOCLOUD_TEST_VECTOR || "assets/demo/vectors/demo.geojson";

(async () => {
  const { GeoCloudClient } = await import(pathToFileURL(path.join(webRoot, "dist/index.js")));
  const client = new GeoCloudClient({ httpBase: base });
  const datasets = [], scenes = [];
  const register = async (dataset) => {
    const record = await client.datasets.register(dataset);
    datasets.push(record.id);
    return record;
  };
  const create = async (scene) => {
    const record = await client.scenes.create(scene);
    scenes.push(record.id);
    return record;
  };
  const browser = await chromium.launch({ channel: "chrome", headless: true, chromiumSandbox: true });
  const context = await browser.newContext();
  let sockets = 0;
  const errors = [];
  async function open(scene) {
    const page = await context.newPage();
    page.on("pageerror", error => errors.push(error.message));
    page.on("websocket", () => sockets++);
    await page.goto(base + "/api/models");
    await page.evaluate(async (scene) => {
      const { Viewer, Tileset3D, GeoJsonDataSource } = await import("/web/dist/geocloud.bundle.js");
      window.GeoCloudSdk = { Tileset3D, GeoJsonDataSource };
      const map = document.createElement("div");
      map.style.height = "400px";
      document.body.replaceChildren(map);
      window.viewer = new Viewer(map, { initialScene: scene });
      await viewer.init();
    }, scene);
    await page.waitForFunction(() => document.querySelector("video")?.currentTime > 0.2, null, { timeout: 30000 });
    await page.evaluate(() => { window.stream = document.querySelector("video").srcObject; });
    return page;
  }
  const count = (page) => page.evaluate(() => document.querySelector("video").getVideoPlaybackQuality().totalVideoFrames);
  const continues = (page, before) => page.waitForFunction((before) => {
    const video = document.querySelector("video");
    return video?.srcObject === window.stream && video.getVideoPlaybackQuality().totalVideoFrames > before + 4;
  }, before, { timeout: 15000 });

  try {
    const vector = await register({ id: key + "-vector", kind: "vector", path: vectorPath });
    const baseGlobe = await create({ id: key + "-base", mode: "globe",
      layers: [{ id: "features", datasetId: vector.id }] });
    const a = await open(baseGlobe.id);
    const generation = (await client.request("/api/engine/status")).workerGeneration;
    const b = await open("empty");
    const beforeB = await count(b);

    await register({ id: key + "-terrain", kind: "terrain", assetId: 1 });
    await register({ id: key + "-imagery", kind: "imagery", assetId: 2 });
    const globe = await create({ id: key + "-map", mode: "globe",
      camera: { lon: 112.94, lat: 28.23, rangeM: 1200 },
      layers: [{ id: "surface", datasetId: key + "-terrain" },
               { id: "image", datasetId: key + "-imagery" },
               { id: "features", datasetId: vector.id }] });
    const beforeA = await count(a);
    await a.evaluate(id => viewer.scene.select(id), globe.id);
    await a.evaluate(async () => {
      const ds = await window.GeoCloudSdk.GeoJsonDataSource.fromLayerId("features");
      await viewer.dataSources.add(ds);
      await ds.setShow(false);
      await ds.setShow(true);
    });
    await Promise.all([continues(a, beforeA), continues(b, beforeB)]);

    const saved = await client.scenes.save({ ...globe, name: "Updated scene" });
    await assert.rejects(client.scenes.save({ ...globe, name: "Outdated edit" }), error => error.status === 409);
    assert.equal(saved.revision, 2);
    const reload = await a.evaluate(id => viewer.scene.select(id), globe.id);
    assert.equal(reload.sceneReplaced, true);
    await assert.rejects(client.datasets.remove(vector.id, vector.revision), error => error.status === 409);
    assert.equal(sockets, 2);
    assert.equal((await client.request("/api/engine/status")).workerGeneration, generation);
    console.log("PASS live dataset/scene registration, persistence revisions, two isolated video sessions");

    if (process.env.GEOCLOUD_TEST_TILESET) {
      const tiles = await register({ id: key + "-tiles", kind: "tileset", url: process.env.GEOCLOUD_TEST_TILESET });
      await a.evaluate(async (id) => {
        const tileset = await window.GeoCloudSdk.Tileset3D.fromLayerId(id);
        await viewer.scene.primitives.add(tileset);
        await viewer.scene.primitives.remove(tileset);
      }, tiles.id);
      console.log("PASS 3D Tiles registered after the scene was loaded");
    }

    const full = await context.newPage();
    await full.goto(base + "/api/models");
    const fullStatus = await full.evaluate(async () => {
      const { Viewer, Tileset3D, GeoJsonDataSource } = await import("/web/dist/geocloud.bundle.js");
      window.GeoCloudSdk = { Tileset3D, GeoJsonDataSource };
      const viewer = new Viewer(null);
      try { await viewer.init(); return null; }
      catch (error) { return error.status; }
      finally { await viewer.destroy(); }
    });
    assert.equal(fullStatus, 409);
    await full.close();

    await Promise.all([a, b].map(page => page.evaluate(() => viewer.scene.select("empty"))));
    await Promise.all([a, b].map(page => page.evaluate(() => viewer.destroy())));
    assert.deepEqual(errors, []);
    console.log("PASS admission limit, clearing scenes and releasing sessions");
  } finally {
    await browser.close();
    for (const id of scenes.reverse()) {
      const record = await client.scenes.get(id);
      await client.scenes.remove(id, record.revision);
    }
    for (const id of datasets.reverse()) {
      const record = await client.datasets.get(id);
      await client.datasets.remove(id, record.revision);
    }
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
