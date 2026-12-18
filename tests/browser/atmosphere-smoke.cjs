const assert = require("node:assert/strict");
const path = require("node:path");
const { createRequire } = require("node:module");
const { chromium } = createRequire(path.resolve(__dirname, "../../web/package.json"))("playwright");
const base = process.env.GEOCLOUD_TEST_URL || "http://127.0.0.1:8094";

(async () => {
  const browser = await chromium.launch({ channel: "chrome", headless: true, chromiumSandbox: true });
  const page = await browser.newPage({ viewport: { width: 1280, height: 720 } });
  try {
    await page.goto(base + "/api/models");
    await page.evaluate(async () => {
      const api = await import("/web/dist/geocloud.bundle.js");
      window.api = api;
      const map = document.createElement("div");
      map.style.height = "100vh";
      document.body.replaceChildren(map);
      window.viewer = new api.Viewer(map);
      await viewer.init();
      viewer.scene.clouds.show = false;
      viewer.scene.fog.heightFogDensity = 0;
      for (const stage of ["bloom", "lightShafts", "lensFlare", "autoExposure"]) {
        viewer.scene.postProcessStages[stage].enabled = false;
      }
      viewer.clock.shouldAnimate = false;
      viewer.clock.currentTime = api.JulianDate.fromIso8601("2026-06-21T10:30:00Z");
    });
    for (const [pitch, range] of [[-0.65, 100000], [-0.8, 110000]]) {
      const before = await page.evaluate(async ([pitch, range]) => {
        await viewer.camera.lookAt(api.Cartesian3.fromDegrees(8, 47, 0), new api.HeadingPitchRange(0, pitch, range));
        return document.querySelector("video").getVideoPlaybackQuality().totalVideoFrames;
      }, [pitch, range]);
      await page.waitForFunction(n => document.querySelector("video").getVideoPlaybackQuality().totalVideoFrames > n + 30,
        before, { timeout: 20000 });
      const jump = await page.evaluate(() => {
        const canvas = document.createElement("canvas");
        canvas.width = 320;
        canvas.height = 180;
        const ctx = canvas.getContext("2d");
        ctx.drawImage(document.querySelector("video"), 0, 0, 320, 180);
        const pixels = ctx.getImageData(0, 0, 320, 180).data;
        // A white ellipsoid isolates the atmosphere from imagery and cloud edges.
        // Average a narrow strip around the center. Scan across the old 128 km contour.
        let previous;
        let largest = 0;
        for (let y = 27; y < 135; y++) {
          const row = [0, 0, 0];
          for (let x = 144; x < 176; x++) {
            const i = (y * 320 + x) * 4;
            for (let c = 0; c < 3; c++) row[c] += pixels[i + c] / 32;
          }
          if (previous) largest = Math.max(largest, ...row.map((v, c) => Math.abs(v - previous[c])));
          previous = row;
        }
        return largest;
      });
      console.log("atmosphere row discontinuity", pitch, jump.toFixed(3));
      assert.ok(jump < 4, "aerial perspective should remain continuous across the LUT range");
    }
    console.log("PASS atmospheric distance transition at two camera angles");
  } finally {
    await page.evaluate(() => window.viewer?.destroy()).catch(() => {});
    await browser.close();
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
