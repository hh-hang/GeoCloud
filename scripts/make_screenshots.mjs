#!/usr/bin/env node
/**
 * Generate 8:5 thumbnail screenshots for GeoCloud examples into examples/screenshots/<id>.jpg.
 *
 * Usage:
 *   node scripts/make_screenshots.mjs [exampleId...] [--url http://127.0.0.1:8080]
 *       [--width 800] [--height 500] [--quality 0.9]
 *       [--min-wait 3500] [--max-wait 12000] [--settle 600]
 *       [--channel chrome] [--headed]
 */
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");
const webRoot = path.join(repoRoot, "web");
const requireFromWeb = createRequire(path.join(webRoot, "package.json"));

function parseArgs(argv) {
  const options = {
    url: process.env.GEOCLOUD_URL || "http://127.0.0.1:8080",
    outDir: path.join(repoRoot, "examples", "screenshots"),
    width: 800,
    height: 500,
    quality: 0.9,
    minWaitMs: 3500,
    maxWaitMs: 12000,
    settleMs: 600,
    channel: process.env.GEOCLOUD_BROWSER_CHANNEL || "chrome",
    headed: false,
    ids: [],
  };

  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    const next = () => {
      if (i + 1 >= argv.length) throw new Error(`Missing value for ${arg}`);
      return argv[++i];
    };
    if (arg === "--url") options.url = next().replace(/\/+$/, "");
    else if (arg === "--out") options.outDir = path.resolve(next());
    else if (arg === "--width") options.width = Number(next());
    else if (arg === "--height") options.height = Number(next());
    else if (arg === "--quality") options.quality = Number(next());
    else if (arg === "--min-wait") options.minWaitMs = Number(next());
    else if (arg === "--max-wait") options.maxWaitMs = Number(next());
    else if (arg === "--settle") options.settleMs = Number(next());
    else if (arg === "--channel") options.channel = next();
    else if (arg === "--headed") options.headed = true;
    else if (arg === "--help" || arg === "-h") {
      console.log(
        "Usage: node scripts/make_screenshots.mjs [exampleId...] [--url http://127.0.0.1:8080]\n" +
        "       [--out examples/screenshots] [--width 800] [--height 500] [--quality 0.9]\n" +
        "       [--min-wait 3500] [--max-wait 12000] [--settle 600] [--channel chrome] [--headed]"
      );
      process.exit(0);
    } else if (arg.startsWith("-")) {
      throw new Error(`Unknown option: ${arg}`);
    } else {
      options.ids.push(arg);
    }
  }

  if (!Number.isInteger(options.width) || options.width < 16) throw new Error("Invalid --width");
  if (!Number.isInteger(options.height) || options.height < 16) throw new Error("Invalid --height");
  if (!Number.isFinite(options.quality) || options.quality <= 0 || options.quality > 1) {
    throw new Error("Invalid --quality (expected 0 < quality <= 1)");
  }
  return options;
}

async function launchBrowser(chromium, { channel, headed }) {
  const candidates = [channel, channel === "chrome" ? "msedge" : "chrome", undefined];
  let lastError;
  for (const candidate of candidates) {
    try {
      const opts = { headless: !headed, chromiumSandbox: true };
      if (candidate) opts.channel = candidate;
      return await chromium.launch(opts);
    } catch (error) {
      lastError = error;
    }
  }
  throw lastError;
}

async function main() {
  const options = parseArgs(process.argv.slice(2));
  const { chromium } = requireFromWeb("playwright");

  const catalogRes = await fetch(`${options.url}/api/examples`);
  if (!catalogRes.ok) {
    throw new Error(`Failed to fetch ${options.url}/api/examples (HTTP ${catalogRes.status}). Is GeoCloud running?`);
  }
  const catalog = await catalogRes.json();
  const allExamples = Array.isArray(catalog.examples) ? catalog.examples : [];
  if (!allExamples.length) {
    throw new Error("No examples found in /api/examples.");
  }

  const byId = new Map(allExamples.map((entry) => [entry.id, entry]));
  const targets = options.ids.length
    ? options.ids.map((id) => {
        const entry = byId.get(id);
        if (!entry) throw new Error(`Unknown example id: ${id} (available: ${[...byId.keys()].join(", ")})`);
        return entry;
      })
    : allExamples;

  fs.mkdirSync(options.outDir, { recursive: true });

  const browser = await launchBrowser(chromium, options);
  const context = await browser.newContext({ viewport: { width: 1280, height: 720 } });
  const page = await context.newPage();
  const pageErrors = [];
  page.on("pageerror", (error) => pageErrors.push(error.message));

  try {
    // Load same-origin minimal page so we do not open an extra workbench viewer slot.
    await page.goto(`${options.url}/api/models`, { waitUntil: "domcontentloaded" });

    await page.evaluate(async (firstSceneId) => {
      const sdk = await import("/web/dist/geocloud.bundle.js?v=pixels");
      window.__gcSdk = sdk;
      document.body.style.cssText = "margin:0;background:#000;overflow:hidden";
      const map = document.createElement("div");
      map.id = "capture-map";
      map.style.cssText = "width:100vw;height:100vh";
      document.body.replaceChildren(map);

      window.__gcConnect = async (sceneId) => {
        if (window.__gcViewer) {
          await window.__gcViewer.destroy().catch(() => {});
          window.__gcViewer = null;
        }
        window.__gcTileset = null;
        window.__gcVector = null;
        const viewer = new sdk.Viewer(map, { initialScene: sceneId });
        await viewer.init();
        window.__gcViewer = viewer;
      };

      await window.__gcConnect(firstSceneId);
    }, targets[0].id);

    for (let index = 0; index < targets.length; index++) {
      const example = targets[index];
      const minWaitMs = example.id === "geojson"
        ? Math.max(options.minWaitMs, 6000)
        : example.layers?.some((layer) => layer.kind === "tileset")
          ? Math.max(options.minWaitMs, 4500)
          : options.minWaitMs;
      const maxWaitMs = example.id === "geojson"
        ? Math.max(options.maxWaitMs, 18000)
        : options.maxWaitMs;
      const started = Date.now();

      const capture = await page.evaluate(
        async ({ example, isFirst, width, height, quality, minWaitMs, maxWaitMs, settleMs }) => {
          const { Cartesian3, GeoMath, HeadingPitchRange, JulianDate, Tileset3D, GeoJsonDataSource } = window.__gcSdk;
          const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
          const applyCamera = async (camera) => {
            if (!camera) return;
            if (camera.headingDeg != null || camera.pitchDeg != null) {
              await window.__gcViewer.camera.lookAt(
                Cartesian3.fromDegrees(camera.lon, camera.lat, camera.heightM ?? 0),
                new HeadingPitchRange(
                  GeoMath.toRadians(camera.headingDeg ?? 0),
                  GeoMath.toRadians(camera.pitchDeg ?? -45),
                  camera.rangeM,
                ),
              );
            } else {
              await window.__gcViewer.camera.setView({
                destination: Cartesian3.fromDegrees(camera.lon, camera.lat, camera.rangeM),
              });
            }
          };

          if (window.__gcCatalog && example.id !== "geojson") {
            await window.__gcCatalog.destroy().catch(() => {});
            window.__gcCatalog = null;
          }

          const removePreviousTileset = async () => {
            if (window.__gcTileset && !window.__gcTileset.isDestroyed()) {
              await window.__gcViewer.scene.primitives.remove(window.__gcTileset).catch(() => {});
            }
            window.__gcTileset = null;
          };

          if (!isFirst) {
            const result = await window.__gcViewer.scene.select(example.id);
            if (result.changed) {
              await window.__gcConnect(example.id);
              await applyCamera(example.camera);
            } else if (!result.sceneReplaced) {
              await removePreviousTileset();
              await applyCamera(example.camera);
            } else {
              window.__gcTileset = null;
              window.__gcVector = null;
            }
          }

          const video = document.querySelector("video");
          const waitForVideo = async (timeoutMs = 20000) => {
            const deadline = Date.now() + timeoutMs;
            while (Date.now() < deadline) {
              if (video && video.readyState >= 2 && video.videoWidth > 0 && video.videoHeight > 0 && video.currentTime > 0.1) {
                return;
              }
              await sleep(100);
            }
            throw new Error("Timed out waiting for decoded video frames");
          };
          await waitForVideo();

          const runtimeTileset = example.layers?.find((layer) => layer.kind === "tileset" && layer.runtime);
          if (runtimeTileset) {
            const tileset = await Tileset3D.fromLayerId(runtimeTileset.id);
            await window.__gcViewer.scene.primitives.add(tileset);
            window.__gcTileset = tileset;
          }

          // 优先使用示例自身配置的模拟时间；未配置时按示例地点选用合适光照时段。
          if (window.__gcViewer.clock) {
            window.__gcViewer.clock.shouldAnimate = false;
            const iso = example.clock
              ?? (example.id === "geojson"
                ? "2026-06-21T04:30:00.000Z"
                : "2026-06-21T10:30:00.000Z");
            window.__gcViewer.clock.currentTime = JulianDate.fromIso8601(iso);
          }

          const vectorLayer = example.layers?.find((layer) => layer.kind === "vector");
          if (vectorLayer) {
            const ds = await GeoJsonDataSource.fromLayerId(vectorLayer.id);
            await window.__gcViewer.dataSources.add(ds);
            window.__gcVector = ds;
          }

          if (example.id === "geojson") {
            let mountVectorCatalog;
            try {
              ({ mountVectorCatalog } = await import("/shared/vector-catalog.js"));
            } catch {
              ({ mountVectorCatalog } = await import("/examples/shared/vector-catalog.js"));
            }
            window.__gcCatalog = mountVectorCatalog(window.__gcViewer);
            const result = await window.__gcCatalog.ready;
            if (!result?.vectorCount || !result?.markCount || result.error) {
              throw new Error(result?.error || "矢量与标注未完成加载");
            }
          }

          // Sample video frames until streaming tiles/LOD settle.
          const probe = document.createElement("canvas");
          probe.width = 160;
          probe.height = 100;
          const probeCtx = probe.getContext("2d", { willReadFrequently: true });

          const grabSample = () => {
            const vw = video.videoWidth;
            const vh = video.videoHeight;
            const targetRatio = probe.width / probe.height;
            let sx = 0, sy = 0, sw = vw, sh = vh;
            if (vw / vh > targetRatio) {
              sw = Math.round(vh * targetRatio);
              sx = Math.round((vw - sw) / 2);
            } else {
              sh = Math.round(vw / targetRatio);
              sy = Math.round((vh - sh) / 2);
            }
            probeCtx.drawImage(video, sx, sy, sw, sh, 0, 0, probe.width, probe.height);
            const data = probeCtx.getImageData(0, 0, probe.width, probe.height).data;
            let lumaSum = 0;
            const pixels = probe.width * probe.height;
            for (let p = 0; p < data.length; p += 4) {
              lumaSum += 0.299 * data[p] + 0.587 * data[p + 1] + 0.114 * data[p + 2];
            }
            return { data: new Uint8ClampedArray(data), meanLuma: lumaSum / pixels };
          };

          const meanDiff = (a, b) => {
            let sum = 0;
            const count = a.length / 4;
            for (let p = 0; p < a.length; p += 4) {
              sum += (Math.abs(a[p] - b[p]) + Math.abs(a[p + 1] - b[p + 1]) + Math.abs(a[p + 2] - b[p + 2])) / 3;
            }
            return sum / count;
          };

          await sleep(minWaitMs);
          const deadline = Date.now() + Math.max(0, maxWaitMs - minWaitMs);
          let previous = grabSample();
          let stableCount = 0;
          let lastDiff = Infinity;

          while (Date.now() < deadline) {
            await sleep(settleMs);
            const current = grabSample();
            lastDiff = meanDiff(previous.data, current.data);
            previous = current;
            if (current.meanLuma > 6 && lastDiff < 1.2) {
              stableCount++;
              if (stableCount >= 2) break;
            } else {
              stableCount = 0;
            }
          }

          // Center-crop the native WebRTC video frame to exact target aspect ratio.
          const out = document.createElement("canvas");
          out.width = width;
          out.height = height;
          const outCtx = out.getContext("2d");
          outCtx.imageSmoothingEnabled = true;
          outCtx.imageSmoothingQuality = "high";
          const vw = video.videoWidth;
          const vh = video.videoHeight;
          const targetRatio = width / height;
          let sx = 0, sy = 0, sw = vw, sh = vh;
          if (vw / vh > targetRatio) {
            sw = Math.round(vh * targetRatio);
            sx = Math.round((vw - sw) / 2);
          } else {
            sh = Math.round(vw / targetRatio);
            sy = Math.round((vh - sh) / 2);
          }
          outCtx.drawImage(video, sx, sy, sw, sh, 0, 0, width, height);

          return {
            dataUrl: out.toDataURL("image/jpeg", quality),
            videoWidth: vw,
            videoHeight: vh,
            meanLuma: Number(previous.meanLuma.toFixed(1)),
            lastDiff: Number(lastDiff.toFixed(2)),
            settled: stableCount >= 2,
          };
        },
        {
          example,
          isFirst: index === 0,
          width: options.width,
          height: options.height,
          quality: options.quality,
          minWaitMs,
          maxWaitMs,
          settleMs: options.settleMs,
        },
      );

      const base64 = capture.dataUrl.replace(/^data:image\/jpeg;base64,/, "");
      const outPath = path.join(options.outDir, `${example.id}.jpg`);
      fs.writeFileSync(outPath, Buffer.from(base64, "base64"));
      const kb = (fs.statSync(outPath).size / 1024).toFixed(1);
      const elapsedSec = ((Date.now() - started) / 1000).toFixed(1);
      console.log(
        `[OK] ${example.id} -> ${path.relative(repoRoot, outPath)} (${options.width}x${options.height}, ${kb} KB, ` +
        `src=${capture.videoWidth}x${capture.videoHeight}, luma=${capture.meanLuma}, diff=${capture.lastDiff}, ` +
        `${capture.settled ? "settled" : "timeout"}, ${elapsedSec}s)`
      );
    }

    if (pageErrors.length) {
      console.warn("Page errors observed during capture:", pageErrors);
    }
  } finally {
    await page.evaluate(async () => {
      if (window.__gcCatalog) await window.__gcCatalog.destroy().catch(() => {});
      if (window.__gcViewer) await window.__gcViewer.destroy().catch(() => {});
    }).catch(() => {});
    await browser.close();
  }
}

main().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
