const assert = require("node:assert/strict");
const path = require("node:path");
const { createRequire } = require("node:module");
const { chromium } = createRequire(path.resolve(__dirname, "../../web/package.json"))("playwright");
const base = process.env.GEOCLOUD_TEST_URL || "http://127.0.0.1:8094";
const errors = [];
const frames = page => page.evaluate(() => document.querySelector("video").getVideoPlaybackQuality().totalVideoFrames);
const continueVideo = (page, before) => page.waitForFunction(before => {
  const video = document.querySelector("video");
  return video.srcObject === window.originalStream && video.getVideoPlaybackQuality().totalVideoFrames > before + 6;
}, before, { timeout: 15000 });
async function pixels(page) {
  return page.evaluate(() => {
    const canvas = document.createElement("canvas");
    canvas.width = 96; canvas.height = 54;
    const context = canvas.getContext("2d");
    context.drawImage(document.querySelector("video"), 0, 0, 96, 54);
    return Array.from(context.getImageData(0, 0, 96, 54).data).filter((value, index) => index % 4 !== 3 && value > 30).length;
  });
}
async function skyPixels(page, show, coverage) {
  await page.evaluate(({ show, coverage }) => {
    viewer.scene.clouds.show = show;
    viewer.scene.clouds.coverage = coverage;
  }, { show, coverage });
  // Let the scene update reach the encoder and the temporal filter settle.
  await continueVideo(page, await frames(page) + 12);
  return page.evaluate(() => {
    const canvas = document.createElement("canvas");
    canvas.width = 96;
    canvas.height = 54;
    const ctx = canvas.getContext("2d");
    ctx.drawImage(document.querySelector("video"), 0, 0, 96, 54);
    // Only compare the upper sky above the horizon, independent of terrain and imagery loading.
    return Array.from(ctx.getImageData(0, 0, 96, 22).data).filter((_, i) => i % 4 !== 3);
  });
}

function meanDifference(a, b) {
  return a.reduce((sum, value, i) => sum + Math.abs(value - b[i]), 0) / a.length;
}

function blueSkyFraction(pixels) {
  let blue = 0;
  for (let i = 0; i < pixels.length; i += 3) {
    if (pixels[i + 2] > pixels[i] + 25 && pixels[i + 2] > pixels[i + 1] + 5) blue++;
  }
  return blue / (pixels.length / 3);
}

(async () => {
  const browser = await chromium.launch({ channel: "chrome", headless: true, chromiumSandbox: true });
  const context = await browser.newContext();
  let sockets = 0;
  async function open(options = {}, origin = base, h264 = false) {
    const page = await context.newPage();
    page.on("pageerror", error => errors.push(error.message));
    page.on("websocket", () => sockets++);
    await page.goto(origin === base ? base + "/api/models" : origin + "/");
    await page.evaluate(async ({ base, options, h264 }) => {
      if (h264) {
        const add = RTCPeerConnection.prototype.addTransceiver;
        RTCPeerConnection.prototype.addTransceiver = function (...args) {
          const transceiver = add.apply(this, args);
          if (args[0] === "video") {
            transceiver.setCodecPreferences(RTCRtpReceiver.getCapabilities("video").codecs
              .filter(codec => codec.mimeType.toLowerCase() === "video/h264"));
          }
          return transceiver;
        };
      }
      const { Viewer, Tileset3D, ImageryLayer, Terrain } = await import(base + "/web/dist/geocloud.bundle.js");
      window.GeoCloudSdk = { Tileset3D, ImageryLayer, Terrain };
      const map = document.createElement("div");
      map.style.height = "400px";
      document.body.replaceChildren(map);
      window.viewer = new Viewer(map, { httpBase: base, ...options });
      await viewer.init();
      window.originalStream = document.querySelector("video").srcObject;
    }, { base, options, h264 });
    await page.waitForFunction(() => document.querySelector("video")?.currentTime > .2, null, { timeout: 30000 });
    const before = await frames(page);
    await continueVideo(page, before);
    return page;
  }
  try {
    const catalog = await (await context.request.get(base + "/api/scenes")).json();
    const datasets = await (await context.request.get(base + "/api/datasets")).json();
    const a = await open();
    const b = await open({ globe: false });
    assert.ok(await pixels(a) > await pixels(b) + 500, "default globe differs from explicit empty Viewer");
    const state = await (await context.request.get(base + "/api/engine/status")).json();
    const generation = state.workerGeneration;
    console.log("PASS default Viewer creates a globe; globe:false remains empty");

    const beforeB = await frames(b);
    await b.evaluate(async () => { window.globe = await viewer.scene.createGlobe(); });
    let current = await frames(a);
    await Promise.all([continueVideo(a, current), continueVideo(b, beforeB)]);
    assert.ok(await pixels(b) > 100);
    await b.evaluate(async () => {
      await window.globe.destroy();
      if (!window.globe.isDestroyed()) throw Error("globe not retired");
      await viewer.scene.createGlobe();
    });
    current = await frames(b);
    await continueVideo(b, current);
    console.log("PASS dynamic globe creation and destruction preserve both video connections");

    if (process.env.GEOCLOUD_TEST_TILESET) {
      await a.evaluate(async url => {
        const tileset = await window.GeoCloudSdk.Tileset3D.fromUrl(url);
        await viewer.scene.primitives.add(tileset);
        if (tileset.isDestroyed()) throw Error("tileset was not loaded");
        await tileset.destroy();
        await tileset.destroy();
      }, process.env.GEOCLOUD_TEST_TILESET);
      console.log("PASS direct 3D Tiles URL load returns an idempotently removable handle");
    }

    const illegal = await b.evaluate(async () => {
      try {
        const tileset = await window.GeoCloudSdk.Tileset3D.fromUrl("http://unlisted.invalid/tileset.json");
        await viewer.scene.primitives.add(tileset);
        return false;
      } catch (error) { return error.status === 403; }
    });
    assert.equal(illegal, true);

    const idA = await a.evaluate(() => viewer.session.sceneId);
    const isolated = await b.evaluate(async id => {
      try { await viewer.scene.select(id); return false; } catch { return true; }
    }, idA);
    assert.equal(isolated, true);
    assert.equal(sockets, 2);
    assert.equal((await (await context.request.get(base + "/api/engine/status")).json()).workerGeneration, generation);
    await Promise.all([a, b].map(page => page.evaluate(() => viewer.destroy())));

    // HTTP stop can finish before the native render/encode queues have drained.
    const deadline = Date.now() + 10000;
    for (;;) {
      const status = await (await context.request.get(base + "/api/engine/status")).json();
      assert.equal(status.workerGeneration, generation);
      if (status.state === "idle" && status.pool.active < status.pool.capacity) break;
      assert.ok(Date.now() < deadline, "native worker did not free a slot after destroy()");
      await new Promise(resolve => setTimeout(resolve, 100));
    }
    const h264 = await open({}, base, true);
    current = await frames(h264);
    await continueVideo(h264, current);
    const codec = await h264.evaluate(async () => {
      const stats = await viewer.getStats();
      for (const report of stats.values()) {
        if (report.type === "inbound-rtp" && report.kind === "video") return stats.get(report.codecId)?.mimeType;
      }
    });
    assert.equal(codec?.toLowerCase(), "video/h264");
    assert.ok(await pixels(h264) > 100);
    await h264.evaluate(async () => {
      const { Cartesian3, HeadingPitchRange, JulianDate } = await import("/web/dist/geocloud.bundle.js");
      viewer.clock.shouldAnimate = false;
      viewer.clock.currentTime = JulianDate.fromIso8601("2026-06-21T10:30:00Z");
      await viewer.camera.lookAt(Cartesian3.fromDegrees(8, 47, 0), new HeadingPitchRange(0, -0.035, 9000));
    });
    const coverage = await h264.evaluate(() => viewer.scene.clouds.coverage);
    const clear = await skyPixels(h264, false, coverage);
    const cloudy = await skyPixels(h264, true, coverage);
    const fixedTime = await skyPixels(h264, true, coverage);
    const zeroCoverage = await skyPixels(h264, true, 0);
    assert.ok(meanDifference(clear, cloudy) > 5, "enabling clouds should change the sky");
    assert.ok(blueSkyFraction(cloudy) > 0.25, "default fair-weather sky should retain visible blue gaps");
    assert.ok(meanDifference(cloudy, fixedTime) < 5, "fixed simulation time should keep weather stable");
    assert.ok(meanDifference(clear, zeroCoverage) < 5, "zero coverage should clear clouds and history");
    const restored = await skyPixels(h264, true, coverage);
    assert.ok(meanDifference(cloudy, restored) < 5, "re-enabling clouds should restore the same weather");
    console.log("PASS cloud visibility, fixed-time weather, and zero coverage on the decoded video");
    await h264.evaluate(() => viewer.destroy());
    console.log("PASS H.264 encoder negotiation preserves the session resource catalog");

    assert.deepEqual(await (await context.request.get(base + "/api/scenes")).json(), catalog);
    assert.deepEqual(await (await context.request.get(base + "/api/datasets")).json(), datasets);
    assert.deepEqual(errors, []);
    console.log("PASS temporary resources stay out of the saved catalog; sessions remain isolated");
  } finally { await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
