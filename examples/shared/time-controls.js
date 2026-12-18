import { JulianDate } from "/web/dist/geocloud.bundle.js?v=pixels";

const DAY_SECONDS = 86400;

// This panel interpolates the server-driven clock for display. It writes the
// estimated position back only when the user changes playback or seeks.
export function mountTimeControls(gui) {
  const folder = gui.addFolder("时间 · UTC+0");
  folder.domElement.classList.add("clock-folder");
  const host = document.createElement("div");
  host.className = "clock-controls";
  host.innerHTML = `
    <fieldset class="clock-fields" disabled>
      <label class="clock-row" for="clock-date"><span>日期</span>
        <input id="clock-date" type="date" aria-label="日期（UTC+0）" required>
      </label>
      <label class="clock-row" for="clock-time"><span>时间</span>
        <input id="clock-time" type="time" step="1" aria-label="时间（UTC+0）" required>
      </label>
      <div class="clock-day">
        <input id="clock-timeline" type="range" min="0" max="86399" step="1" aria-label="当天时间轴（UTC+0）">
        <div class="clock-day-labels" aria-hidden="true"><span>00:00</span><span>12:00</span><span>23:59</span></div>
      </div>
      <div class="clock-actions">
        <button type="button" data-clock-action="play" aria-label="播放时间">播放</button>
        <button type="button" data-clock-action="now">回到现在</button>
        <span class="clock-status">未连接</span>
      </div>
      <label class="clock-row" for="clock-speed"><span>倍速</span>
        <select id="clock-speed" aria-label="时间倍速">
          <option value="1">1×</option><option value="10">10×</option>
          <option value="60">60×</option><option value="600">600×</option>
          <option value="3600">3600×</option>
        </select>
      </label>
    </fieldset>
    <p class="clock-error" role="status" hidden></p>
  `;
  folder.$children.append(host);
  const find = (selector) => host.querySelector(selector);
  const fields = find("fieldset");
  const dateInput = find("#clock-date");
  const timeInput = find("#clock-time");
  const slider = find("#clock-timeline");
  const speedInput = find("#clock-speed");
  const status = find(".clock-status");
  const error = find(".clock-error");
  const playButton = find('[data-clock-action="play"]');
  const abort = new AbortController();
  const listen = (element, event, listener) => element.addEventListener(event, listener, { signal: abort.signal });
  let clock = null;
  let anchor = null;
  let disposed = false;
  let scrubbing = false;
  let lastPaint = "";

  function sample() {
    if (!clock) return anchor?.seconds ?? null;
    const source = clock.currentTime.toUnixSeconds();
    const multiplier = clock.multiplier;
    const playing = clock.shouldAnimate;
    const now = performance.now();
    if (!anchor || source !== anchor.source || multiplier !== anchor.multiplier || playing !== anchor.playing) {
      anchor = { seconds: source, source, multiplier, playing, wall: now };
    }
    return anchor.seconds + (anchor.playing ? (now - anchor.wall) / 1000 * anchor.multiplier : 0);
  }

  function showError(message = "") {
    error.textContent = message;
    error.hidden = !message;
  }

  function writeTime(seconds) {
    clock.currentTime = JulianDate.fromUnixSeconds(seconds);
    anchor = null;
  }

  function paint(force = false) {
    if (disposed) return;
    const seconds = sample();
    const playing = Boolean(clock?.shouldAnimate);
    status.textContent = !clock ? "未连接" : playing ? "播放中" : "已暂停";
    status.dataset.playing = String(playing);
    fields.disabled = !clock;
    playButton.disabled = !clock;
    playButton.textContent = playing ? "暂停" : "播放";
    playButton.setAttribute("aria-label", playing ? "暂停时间" : "播放时间");
    if (seconds === null) return;
    const iso = new Date(Math.floor(seconds) * 1000).toISOString();
    const day = iso.slice(0, 10);
    const time = iso.slice(11, 19);
    const key = iso.slice(0, 19) + "|" + String(clock?.multiplier);
    if (!force && key === lastPaint) return;
    lastPaint = key;
    if (document.activeElement !== dateInput) dateInput.value = day;
    if (document.activeElement !== timeInput) timeInput.value = time;
    if (!scrubbing) slider.value = String(((Math.floor(seconds) % DAY_SECONDS) + DAY_SECONDS) % DAY_SECONDS);
    slider.setAttribute("aria-valuetext", time + " UTC+0");
    if (clock && document.activeElement !== speedInput) {
      const value = String(clock.multiplier);
      let option = Array.from(speedInput.options).find((item) => item.value === value);
      if (!option) {
        option = new Option(value + "×", value);
        option.dataset.custom = "true";
        speedInput.add(option);
      }
      for (const item of Array.from(speedInput.options)) {
        if (item.dataset.custom && item !== option) item.remove();
      }
      speedInput.value = value;
    }
  }

  function pause() {
    if (!clock || !clock.shouldAnimate) return;
    const seconds = sample();
    // Preserve the played position before shouldAnimate sends the whole environment.
    writeTime(seconds);
    clock.shouldAnimate = false;
    anchor = null;
    paint(true);
  }

  function editDateTime() {
    if (!clock) return;
    const day = dateInput.value;
    let time = timeInput.value;
    if (/^\d{2}:\d{2}$/.test(time)) time += ":00";
    const seconds = Date.parse(day + "T" + time + "Z") / 1000;
    if (!/^\d{4}-\d{2}-\d{2}$/.test(day) || !/^\d{2}:\d{2}:\d{2}$/.test(time) ||
        !Number.isFinite(seconds) || new Date(seconds * 1000).toISOString().slice(0, 19) !== day + "T" + time) {
      showError("请输入有效的 UTC 日期与时间");
      return;
    }
    clock.shouldAnimate = false;
    writeTime(seconds);
    showError();
    paint(true);
  }

  function seek() {
    if (!clock) return;
    const day = dateInput.value;
    const midnight = Date.parse(day + "T00:00:00Z") / 1000;
    if (!Number.isFinite(midnight)) return;
    clock.shouldAnimate = false;
    writeTime(midnight + Number(slider.value));
    showError();
    paint(true);
  }

  listen(dateInput, "change", editDateTime);
  listen(timeInput, "change", editDateTime);
  listen(slider, "pointerdown", () => { if (clock) { pause(); scrubbing = true; } });
  listen(slider, "input", seek);
  const endScrub = () => { scrubbing = false; paint(true); };
  listen(slider, "change", endScrub);
  listen(slider, "pointerup", endScrub);
  listen(slider, "pointercancel", endScrub);
  listen(slider, "blur", endScrub);
  listen(playButton, "click", () => {
    if (!clock) return;
    if (clock.shouldAnimate) {
      pause();
      return;
    }
    writeTime(sample());
    clock.shouldAnimate = true;
    anchor = null;
    showError();
    paint(true);
  });
  listen(find('[data-clock-action="now"]'), "click", () => {
    if (!clock) return;
    clock.shouldAnimate = false;
    clock.currentTime = JulianDate.now();
    anchor = null;
    showError();
    paint(true);
  });
  listen(speedInput, "change", () => {
    if (!clock) return;
    writeTime(sample());
    clock.multiplier = Number(speedInput.value);
    anchor = null;
    showError();
    paint(true);
  });
  // Do not let GUI keyboard gestures or the camera consume input navigation.
  for (const event of ["keydown", "keyup", "pointerdown", "wheel"]) {
    listen(host, event, (e) => e.stopPropagation());
  }
  const timer = setInterval(paint, 100);
  paint();
  return {
    attach(viewer) {
      if (disposed) return;
      clock = viewer.clock;
      anchor = null;
      scrubbing = false;
      showError();
      paint(true);
    },
    detach() {
      if (clock) {
        const seconds = sample();
        anchor = { ...anchor, seconds, playing: false };
      }
      clock = null;
      scrubbing = false;
      showError();
      paint(true);
    },
    pause,
    destroy() {
      if (disposed) return;
      disposed = true;
      clearInterval(timer);
      abort.abort();
      folder.destroy();
      clock = null;
      anchor = null;
    },
  };
}
