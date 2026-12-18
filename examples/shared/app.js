import {
  Viewer,
  Cartesian3,
  DEFAULT_CLOCK_ISO8601,
  GeoMath,
  HeadingPitchRange,
  JulianDate,
} from "/web/dist/geocloud.bundle.js?v=pixels";
import GUI from "../vendor/lil-gui.esm.js";
import Stats from "../vendor/stats.module.js";
import { mountWorkbench } from "./workbench.js";
import { mountCredits } from "./credits.js";
import { mountTimeControls } from "./time-controls.js";
import { mountEnvironmentControls } from "./environment-controls.js";

const video = document.getElementById("video");
const updateCredits = mountCredits(document.getElementById("credits"));
const qs = new URLSearchParams(location.search);
const fitVideo = qs.get("fit") === "1";
document.body.classList.toggle("fit-video", fitVideo);
document.body.classList.toggle("full-view", fitVideo);

const liveState = document.getElementById("live-state");
const stageMessage = document.getElementById("stage-message");

const stats = new Stats();
stats.showPanel(0);
stats.dom.classList.add("stats-tl");
const stageTopRow = document.getElementById("stage-top-row");
if (stageTopRow) stageTopRow.prepend(stats.dom);
else document.body.appendChild(stats.dom);
function tickStats() {
  stats.update();
  requestAnimationFrame(tickStats);
}
requestAnimationFrame(tickStats);

const state = {
  status: "未连接",
  port: qs.has("port") ? Number(qs.get("port")) : 8091,
  token: qs.has("token") ? qs.get("token") : "globe-token-A",
};

let initialExamples;
async function fetchExamples() {
  const response = await fetch("/api/examples", { cache: "no-store" });
  return response.ok ? response.json() : null;
}

let viewer = null;
let connecting = false;
let connectionTask = null;
let switching = false;
let renderSample = null;
let stopPerformanceMonitor = null;
const connectedListeners = [];

function notifyConnected() {
  while (connectedListeners.length) {
    const callback = connectedListeners.shift();
    try { callback(); } catch (error) { console.error(error); }
  }
}

function onConnected(callback) {
  if (document.body.dataset.connected === "1" && viewer) {
    callback();
  } else {
    connectedListeners.push(callback);
  }
}

const actions = {
  connect() {
    connectionTask ??= actions.openConnection().finally(() => { connectionTask = null; });
    return connectionTask;
  },
  async openConnection() {
    connecting = true;
    try {
      timeControls.detach();
      environmentControls.detach();
      if (viewer) await viewer.destroy();
      updateCredits();
      let initialScene;
      let initialExample;
      if (!qs.has("token")) {
        const catalog = await (initialExamples ?? fetchExamples());
        initialExamples = undefined;
        initialScene = catalog?.activeId ?? undefined;
        initialExample = catalog?.examples?.find((entry) => entry.id === initialScene);
      }
      viewer = new Viewer(null, {
        initialScene,
        wsPort: qs.has("port") || qs.has("token") ? Number(state.port) : undefined,
        token: qs.has("token") ? String(state.token).trim() : undefined,
        videoElement: video,
      });
      if (initialExample) viewer.scene.globe.show = initialExample.globeShow !== false;
      const activeViewer = viewer;
      viewer.on("performanceUpdated", ({ renderFps, backendLatencyMs }) => {
        if (viewer !== activeViewer) return;
        const prev = renderSample ?? {};
        const nextFps = Number.isFinite(renderFps) && renderFps >= 0 ? renderFps : prev.fps;
        const nextBackendMs = Number.isFinite(backendLatencyMs) && backendLatencyMs >= 0
          ? backendLatencyMs
          : prev.backendLatencyMs;
        if (nextFps !== undefined || nextBackendMs !== undefined) {
          renderSample = {
            fps: nextFps,
            backendLatencyMs: nextBackendMs,
            receivedAt: performance.now(),
          };
        }
      });
      viewer.on("connected", () => setStatus("已连接"));
      viewer.on("disconnected", (e) => {
        if (viewer !== activeViewer) return;
        setStatus(e && e.reason ? `已断开：${e.reason}` : "已断开");
        setConnected(false);
      });
      viewer.on("error", (e) => setStatus(`错误：${e.error}`));
      viewer.on("imageryCredit", (credit) => {
        if (viewer === activeViewer) updateCredits(credit);
      });
      setStatus("正在连接");
      await viewer.init();
      setConnected(true);
      setStatus("已连接");
      notifyConnected();
      return true;
    } catch (e) {
      const failedViewer = viewer;
      viewer = null;
      await failedViewer?.destroy();
      setStatus(String(e));
      setConnected(false);
      return false;
    } finally {
      connecting = false;
    }
  },
};

function waitForVideo() {
  if (video.readyState >= HTMLMediaElement.HAVE_CURRENT_DATA) return Promise.resolve();
  return new Promise((resolve, reject) => {
    const finish = () => {
      clearTimeout(timer);
      video.removeEventListener("loadeddata", finish);
      if (video.readyState >= HTMLMediaElement.HAVE_CURRENT_DATA) resolve();
      else reject(new Error("尚未收到地球画面"));
    };
    const timer = setTimeout(finish, 15000);
    video.addEventListener("loadeddata", finish, { once: true });
  });
}

async function focusExample(camera) {
  if (!camera || !viewer) return;
  if (camera.headingDeg != null || camera.pitchDeg != null) {
    await viewer.camera.lookAt(
      Cartesian3.fromDegrees(camera.lon, camera.lat, camera.heightM ?? 0),
      new HeadingPitchRange(
        GeoMath.toRadians(camera.headingDeg ?? 0),
        GeoMath.toRadians(camera.pitchDeg ?? -45),
        camera.rangeM,
      ),
    );
  } else {
    await viewer.camera.flyTo({
      destination: Cartesian3.fromDegrees(camera.lon, camera.lat, camera.rangeM),
    });
  }
}

function applyExampleClock(clockIso) {
  if (!viewer?.clock) return;
  viewer.clock.shouldAnimate = false;
  viewer.clock.currentTime = JulianDate.fromIso8601(clockIso ?? DEFAULT_CLOCK_ISO8601);
}

async function runExample(example, { previousTileset = null } = {}) {
  timeControls.pause();
  const exampleId = example.id;
  if (connectionTask) await connectionTask;
  if (switching) throw new Error("请等待当前场景切换完成");
  if (qs.has("token")) throw new Error("请打开 GeoCloud 首页后再切换示例");
  switching = true;
  updateStageMessage();
  try {
    if (document.body.dataset.connected !== "1" && !(await actions.connect())) {
      throw new Error("视频连接失败，请刷新网页重试");
    }
    viewer.scene.globe.show = example.globeShow !== false;
    const result = await viewer.scene.select(exampleId);
    const nextExample = result.examples.find((entry) => entry.id === exampleId) ?? example;
    const nextTileset = (example.layers ?? nextExample?.layers)?.find((layer) => layer.runtime)?.id ?? null;
    const camera = example.camera ?? nextExample?.camera;
    const clockIso = example.clock ?? nextExample?.clock;
    if (result.changed || document.body.dataset.connected !== "1") {
      if (!(await actions.connect())) throw new Error("示例已切换，视频连接失败，请刷新网页重试");
      applyExampleClock(clockIso);
      await focusExample(camera);
    } else if (!result.sceneReplaced) {
      if (previousTileset && !previousTileset.isDestroyed()) {
        await viewer.scene.primitives.remove(previousTileset).catch(() => {});
      }
      applyExampleClock(clockIso);
      await focusExample(camera);
    }
    if (nextTileset) await waitForVideo();
    return result;
  } catch (error) {
    if (error.status === 503 && document.body.dataset.connected !== "1") await actions.connect();
    throw error;
  } finally {
    switching = false;
    updateStageMessage();
  }
}

const gui = new GUI({ title: "GeoCloud" });
if (window.matchMedia("(max-width: 768px)").matches) gui.close();
const timeControls = mountTimeControls(gui);
const environmentControls = mountEnvironmentControls(gui);
window.addEventListener("pagehide", () => {
  timeControls.pause();
  timeControls.detach();
  environmentControls.detach();
});
window.addEventListener("pageshow", () => {
  if (document.body.dataset.connected === "1" && viewer) {
    timeControls.attach(viewer);
    environmentControls.attach(viewer);
  }
});

const metrics = { resolution: "—", renderFps: "—", videoFps: "—", latency: "—" };
const performanceFolder = gui.addFolder("性能");
const resolutionCtrl = performanceFolder.add(metrics, "resolution").name("视频分辨率").disable();
const metricControls = [
  resolutionCtrl,
  performanceFolder.add(metrics, "renderFps").name("后端渲染帧率").disable(),
  performanceFolder.add(metrics, "videoFps").name("视频呈现帧率").disable(),
  performanceFolder.add(metrics, "latency").name("视频延迟（估计）").disable(),
];

function currentVideoResolution() {
  return video.videoWidth > 0 && video.videoHeight > 0
    ? `${video.videoWidth} × ${video.videoHeight}`
    : null;
}

function updateResolution(resolution) {
  metrics.resolution = resolution ?? "—";
  resolutionCtrl.updateDisplay();
}

function updatePerformance(renderFps, videoFps, latencyMs, resolution = currentVideoResolution()) {
  metrics.resolution = resolution ?? "—";
  metrics.renderFps = renderFps == null ? "—" : `${renderFps.toFixed(1)} FPS`;
  metrics.videoFps = videoFps == null ? "—" : `${videoFps.toFixed(1)} FPS`;
  metrics.latency = latencyMs == null ? "—" : `${Math.round(latencyMs)} ms`;
  for (const control of metricControls) control.updateDisplay();
}

function monitorPerformance() {
  let presentedFrames = null;
  let previousFrames = null;
  let previousTime = performance.now();
  let clientDelayTotal = 0;
  let clientDelaySamples = 0;
  let prevJitterDelay = null;
  let prevJitterCount = null;
  let prevDecodeTime = null;
  let prevDecodedFrames = null;
  let stopped = false;
  let frameRequest;
  const hasFrameCallback = typeof video.requestVideoFrameCallback === "function";

  function onVideoFrame(_, metadata) {
    presentedFrames = metadata.presentedFrames;
    if (Number.isFinite(metadata.receiveTime) && Number.isFinite(metadata.expectedDisplayTime)) {
      const delay = metadata.expectedDisplayTime - metadata.receiveTime;
      if (delay >= 0) {
        clientDelayTotal += delay;
        clientDelaySamples++;
      }
    }
    frameRequest = video.requestVideoFrameCallback(onVideoFrame);
  }

  function readRtcTiming(statsReport) {
    if (!statsReport) return { oneWayNetMs: null, fallbackClientMs: null };
    let oneWayNetMs = null;
    let fallbackClientMs = null;
    for (const report of statsReport.values()) {
      if (report.type === "candidate-pair" && (report.nominated || report.state === "succeeded") &&
          Number.isFinite(report.currentRoundTripTime)) {
        oneWayNetMs = report.currentRoundTripTime * 500;
      } else if (report.type === "inbound-rtp" && report.kind === "video") {
        let jbMs = null;
        if (Number.isFinite(report.jitterBufferDelay) && Number.isFinite(report.jitterBufferEmittedCount)) {
          if (prevJitterDelay !== null && prevJitterCount !== null &&
              report.jitterBufferEmittedCount > prevJitterCount) {
            jbMs = (report.jitterBufferDelay - prevJitterDelay) * 1000 /
              (report.jitterBufferEmittedCount - prevJitterCount);
          }
          prevJitterDelay = report.jitterBufferDelay;
          prevJitterCount = report.jitterBufferEmittedCount;
        }
        let decodeMs = null;
        if (Number.isFinite(report.totalDecodeTime) && Number.isFinite(report.framesDecoded)) {
          if (prevDecodeTime !== null && prevDecodedFrames !== null &&
              report.framesDecoded > prevDecodedFrames) {
            decodeMs = (report.totalDecodeTime - prevDecodeTime) * 1000 /
              (report.framesDecoded - prevDecodedFrames);
          }
          prevDecodeTime = report.totalDecodeTime;
          prevDecodedFrames = report.framesDecoded;
        }
        if (jbMs !== null || decodeMs !== null) {
          fallbackClientMs = (jbMs ?? 0) + (decodeMs ?? 0);
        }
      }
    }
    return { oneWayNetMs, fallbackClientMs };
  }

  if (hasFrameCallback) frameRequest = video.requestVideoFrameCallback(onVideoFrame);
  const timer = setInterval(async () => {
    if (!hasFrameCallback && video.readyState >= 2) {
      const quality = video.getVideoPlaybackQuality?.();
      if (quality) presentedFrames = quality.totalVideoFrames - quality.droppedVideoFrames;
    }
    const now = performance.now();
    const avgClientDelayMs = clientDelaySamples > 0 ? clientDelayTotal / clientDelaySamples : null;
    clientDelayTotal = clientDelaySamples = 0;
    const statsPromise = !document.hidden ? viewer?.getStats?.() : null;
    const statsReport = statsPromise ? await statsPromise.catch(() => null) : null;
    if (stopped) return;

    const sampleFresh = renderSample && now - renderSample.receivedAt < 3500;
    const renderFps = sampleFresh && Number.isFinite(renderSample.fps) ? renderSample.fps : null;
    const backendMs = sampleFresh && Number.isFinite(renderSample.backendLatencyMs)
      ? renderSample.backendLatencyMs
      : null;
    const videoFps = !document.hidden && previousFrames !== null && presentedFrames >= previousFrames
      ? (presentedFrames - previousFrames) * 1000 / (now - previousTime)
      : null;
    const { oneWayNetMs, fallbackClientMs } = readRtcTiming(statsReport);
    const clientDelayMs = avgClientDelayMs ?? fallbackClientMs;
    const latencyMs = !document.hidden && clientDelayMs !== null
      ? (backendMs ?? 0) + (oneWayNetMs ?? 0) + clientDelayMs
      : null;

    updatePerformance(renderFps, videoFps, latencyMs, currentVideoResolution());
    previousFrames = document.hidden ? null : presentedFrames;
    previousTime = now;
  }, 1000);

  return () => {
    stopped = true;
    clearInterval(timer);
    if (frameRequest !== undefined) video.cancelVideoFrameCallback(frameRequest);
  };
}

function setStatus(msg) {
  state.status = msg;
  updateStageMessage();
}

function updateStageMessage() {
  const connected = document.body.dataset.connected === "1";
  const showingVideo = connected && video.srcObject && video.readyState >= HTMLMediaElement.HAVE_CURRENT_DATA;
  liveState.textContent = switching ? "正在切换" : connected ? "已连接" : "未连接";
  stageMessage.hidden = !switching && Boolean(showingVideo);
  if (!stageMessage.hidden) {
    stageMessage.textContent = switching ? "正在切换场景…" : connected ? "正在接收画面…" : state.status;
  }
}

function setConnected(on) {
  document.body.dataset.connected = on ? "1" : "0";
  if (on) {
    timeControls.attach(viewer);
    environmentControls.attach(viewer);
    updateResolution(currentVideoResolution());
    stopPerformanceMonitor ??= monitorPerformance();
  } else {
    timeControls.detach();
    environmentControls.detach();
    updateCredits();
    stopPerformanceMonitor?.();
    stopPerformanceMonitor = null;
    renderSample = null;
    updatePerformance(null, null, null, null);
  }
  updateStageMessage();
}

video.addEventListener("loadeddata", () => {
  if (document.body.dataset.connected === "1") updateResolution(currentVideoResolution());
  updateStageMessage();
});
video.addEventListener("resize", () => {
  if (document.body.dataset.connected === "1") updateResolution(currentVideoResolution());
});
setConnected(false);

async function autoConnect(retries = 8) {
  setStatus("正在连接");
  for (let i = 0; i < retries; i++) {
    if (switching) return;
    await actions.connect();
    if (document.body.dataset.connected === "1") return;
    await new Promise((r) => setTimeout(r, 1000));
  }
}

if (!fitVideo) {
  initialExamples = fetchExamples();
  mountWorkbench(initialExamples, {
    runExample,
    getViewer: () => viewer,
    onConnected,
  });
}
autoConnect();
