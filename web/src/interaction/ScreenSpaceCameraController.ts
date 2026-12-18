import { GeoCloudError } from "../cloud/errors.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { CameraEventType, KeyboardEventModifier } from "./CameraEventType.js";
import type { CameraEventBinding, CameraEventBindingInput } from "./CameraEventType.js";

export type ControllerAction = "rotate" | "zoom" | "tilt" | "look";

export interface ControllerConfigPayload {
  enableInputs: boolean;
  enableCollisionDetection: boolean;
  inertiaSpin: number;
  inertiaZoom: number;
  minimumZoomDistance: number;
  maximumZoomDistance: number | null;
  minimumCollisionTerrainHeight: number;
  minimumTrackBallHeight: number;
  maximumMovementRatio: number;
  zoomFactor: number;
}

function normalizeBindings(input: CameraEventBindingInput): Array<{ eventType: CameraEventType; modifier?: KeyboardEventModifier }> {
  if (input === undefined) return [];
  const rawList = Array.isArray(input) ? input : [input];
  const out: Array<{ eventType: CameraEventType; modifier?: KeyboardEventModifier }> = [];
  for (const item of rawList) {
    if (typeof item === "number") {
      out.push({ eventType: item });
    } else if (item && typeof item === "object" && typeof item.eventType === "number") {
      out.push({ eventType: item.eventType, modifier: item.modifier });
    } else {
      throw new GeoCloudError("Invalid camera event binding", "InvalidArgument");
    }
  }
  return out;
}

function cloneBindings(input: CameraEventBindingInput): CameraEventBinding | CameraEventBinding[] | undefined {
  if (input === undefined) return undefined;
  if (!Array.isArray(input)) return typeof input === "number" ? input : { ...input };
  return input.map((item) => (typeof item === "number" ? item : { ...item }));
}

function matchModifier(ev: { shiftKey?: boolean; ctrlKey?: boolean; metaKey?: boolean; altKey?: boolean }): KeyboardEventModifier | null | "multi" {
  const shift = !!ev.shiftKey;
  const ctrl = !!(ev.ctrlKey || ev.metaKey);
  const alt = !!ev.altKey;
  const count = (shift ? 1 : 0) + (ctrl ? 1 : 0) + (alt ? 1 : 0);
  if (count > 1) return "multi";
  if (shift) return KeyboardEventModifier.SHIFT;
  if (ctrl) return KeyboardEventModifier.CTRL;
  if (alt) return KeyboardEventModifier.ALT;
  return null;
}

function hasBinding(
  bindings: Array<{ eventType: CameraEventType; modifier?: KeyboardEventModifier }>,
  eventType: CameraEventType,
  modifier: KeyboardEventModifier | null,
): boolean {
  return bindings.some((b) => b.eventType === eventType && (b.modifier ?? null) === modifier);
}

/**
 * 屏幕空间相机控制器（对齐 CesiumJS 1.148 `ScreenSpaceCameraController`）。
 * 负责事件映射配置与鼠标/滚轮/多指触控采集，三维球面求交、惯性与防钻地由远端渲染端执行。
 */
export class ScreenSpaceCameraController {
  private _enableInputs = true;
  private _enableRotate = true;
  private _enableTranslate = true;
  private _enableZoom = true;
  private _enableTilt = true;
  private _enableLook = true;
  private _enableCollisionDetection = true;

  private _inertiaSpin = 0.9;
  private _inertiaTranslate = 0.9;
  private _inertiaZoom = 0.8;
  private _minimumZoomDistance = 1.0;
  private _maximumZoomDistance = Number.POSITIVE_INFINITY;
  private _minimumCollisionTerrainHeight = 15000.0;
  private _minimumPickingTerrainHeight = 150000.0;
  private _minimumTrackBallHeight = 7500000.0;
  private _maximumMovementRatio = 0.1;
  private _bounceAnimationTime = 3.0;
  private _zoomFactor = 5.0;

  private _rotateEventTypes: CameraEventBindingInput = CameraEventType.LEFT_DRAG;
  private _translateEventTypes: CameraEventBindingInput = CameraEventType.LEFT_DRAG;
  private _zoomEventTypes: CameraEventBindingInput = [
    CameraEventType.RIGHT_DRAG,
    CameraEventType.WHEEL,
    CameraEventType.PINCH,
  ];
  private _tiltEventTypes: CameraEventBindingInput = [
    CameraEventType.MIDDLE_DRAG,
    CameraEventType.PINCH,
    { eventType: CameraEventType.LEFT_DRAG, modifier: KeyboardEventModifier.CTRL },
    { eventType: CameraEventType.RIGHT_DRAG, modifier: KeyboardEventModifier.CTRL },
  ];
  private _lookEventTypes: CameraEventBindingInput = [
    { eventType: CameraEventType.LEFT_DRAG, modifier: KeyboardEventModifier.SHIFT },
  ];

  private el: HTMLElement | null = null;
  private listeningDom = false;
  private listeningMove = false;
  private raf = 0;

  private activeDrag: {
    pointerId: number;
    action: ControllerAction;
    nx: number;
    ny: number;
    prevNx: number;
    prevNy: number;
    dirty: boolean;
  } | null = null;

  private activeTouches = new Map<number, { nx: number; ny: number }>();
  private pinchState: {
    active: boolean;
    prevMidNx: number;
    prevMidNy: number;
    prevDistPx: number;
    midNx: number;
    midNy: number;
    distPx: number;
    dirty: boolean;
  } | null = null;

  private pendingWheel: { nx: number; ny: number; deltaY: number; width: number; height: number } | null = null;
  private pendingWheelAction: ControllerAction = "zoom";
  private viewportSize = { width: 1280, height: 720 };

  constructor(private readonly transport: SessionTransport) {}

  get enableInputs(): boolean { return this._enableInputs; }
  set enableInputs(value: boolean) {
    this._enableInputs = Boolean(value);
    if (!this._enableInputs) this.cancelActiveGesture();
    this.syncConfig();
  }

  get enableRotate(): boolean { return this._enableRotate; }
  set enableRotate(value: boolean) { this._enableRotate = Boolean(value); }

  get enableTranslate(): boolean { return this._enableTranslate; }
  set enableTranslate(value: boolean) { this._enableTranslate = Boolean(value); }

  get enableZoom(): boolean { return this._enableZoom; }
  set enableZoom(value: boolean) { this._enableZoom = Boolean(value); }

  get enableTilt(): boolean { return this._enableTilt; }
  set enableTilt(value: boolean) { this._enableTilt = Boolean(value); }

  get enableLook(): boolean { return this._enableLook; }
  set enableLook(value: boolean) { this._enableLook = Boolean(value); }

  get enableCollisionDetection(): boolean { return this._enableCollisionDetection; }
  set enableCollisionDetection(value: boolean) {
    this._enableCollisionDetection = Boolean(value);
    this.syncConfig();
  }

  get inertiaSpin(): number { return this._inertiaSpin; }
  set inertiaSpin(value: number) {
    this._inertiaSpin = this.clampUnit(value, "inertiaSpin");
    this.syncConfig();
  }

  get inertiaTranslate(): number { return this._inertiaTranslate; }
  set inertiaTranslate(value: number) {
    this._inertiaTranslate = this.clampUnit(value, "inertiaTranslate");
  }

  get inertiaZoom(): number { return this._inertiaZoom; }
  set inertiaZoom(value: number) {
    this._inertiaZoom = this.clampUnit(value, "inertiaZoom");
    this.syncConfig();
  }

  get minimumZoomDistance(): number { return this._minimumZoomDistance; }
  set minimumZoomDistance(value: number) {
    if (!Number.isFinite(value) || value < 0) {
      throw new GeoCloudError("minimumZoomDistance must be a non-negative finite number", "InvalidArgument");
    }
    this._minimumZoomDistance = value;
    this.syncConfig();
  }

  get maximumZoomDistance(): number { return this._maximumZoomDistance; }
  set maximumZoomDistance(value: number) {
    if (Number.isNaN(value) || value <= 0) {
      throw new GeoCloudError("maximumZoomDistance must be a positive number or Infinity", "InvalidArgument");
    }
    this._maximumZoomDistance = value;
    this.syncConfig();
  }

  get minimumCollisionTerrainHeight(): number { return this._minimumCollisionTerrainHeight; }
  set minimumCollisionTerrainHeight(value: number) {
    if (!Number.isFinite(value) || value < 0) {
      throw new GeoCloudError("minimumCollisionTerrainHeight must be non-negative", "InvalidArgument");
    }
    this._minimumCollisionTerrainHeight = value;
    this.syncConfig();
  }

  get minimumPickingTerrainHeight(): number { return this._minimumPickingTerrainHeight; }
  set minimumPickingTerrainHeight(value: number) {
    if (!Number.isFinite(value) || value < 0) {
      throw new GeoCloudError("minimumPickingTerrainHeight must be non-negative", "InvalidArgument");
    }
    this._minimumPickingTerrainHeight = value;
  }

  get minimumTrackBallHeight(): number { return this._minimumTrackBallHeight; }
  set minimumTrackBallHeight(value: number) {
    if (!Number.isFinite(value) || value < 0) {
      throw new GeoCloudError("minimumTrackBallHeight must be non-negative", "InvalidArgument");
    }
    this._minimumTrackBallHeight = value;
    this.syncConfig();
  }

  get maximumMovementRatio(): number { return this._maximumMovementRatio; }
  set maximumMovementRatio(value: number) {
    if (!Number.isFinite(value) || value <= 0) {
      throw new GeoCloudError("maximumMovementRatio must be a positive finite number", "InvalidArgument");
    }
    this._maximumMovementRatio = value;
    this.syncConfig();
  }

  get bounceAnimationTime(): number { return this._bounceAnimationTime; }
  set bounceAnimationTime(value: number) {
    if (!Number.isFinite(value) || value < 0) {
      throw new GeoCloudError("bounceAnimationTime must be non-negative", "InvalidArgument");
    }
    this._bounceAnimationTime = value;
  }

  get zoomFactor(): number { return this._zoomFactor; }
  set zoomFactor(value: number) {
    if (!Number.isFinite(value) || value <= 0) {
      throw new GeoCloudError("zoomFactor must be a positive finite number", "InvalidArgument");
    }
    this._zoomFactor = value;
    this.syncConfig();
  }

  get rotateEventTypes(): CameraEventBindingInput { return cloneBindings(this._rotateEventTypes); }
  set rotateEventTypes(value: CameraEventBindingInput) {
    normalizeBindings(value);
    this._rotateEventTypes = cloneBindings(value);
  }

  get translateEventTypes(): CameraEventBindingInput { return cloneBindings(this._translateEventTypes); }
  set translateEventTypes(value: CameraEventBindingInput) {
    normalizeBindings(value);
    this._translateEventTypes = cloneBindings(value);
  }

  get zoomEventTypes(): CameraEventBindingInput { return cloneBindings(this._zoomEventTypes); }
  set zoomEventTypes(value: CameraEventBindingInput) {
    normalizeBindings(value);
    this._zoomEventTypes = cloneBindings(value);
  }

  get tiltEventTypes(): CameraEventBindingInput { return cloneBindings(this._tiltEventTypes); }
  set tiltEventTypes(value: CameraEventBindingInput) {
    normalizeBindings(value);
    this._tiltEventTypes = cloneBindings(value);
  }

  get lookEventTypes(): CameraEventBindingInput { return cloneBindings(this._lookEventTypes); }
  set lookEventTypes(value: CameraEventBindingInput) {
    normalizeBindings(value);
    this._lookEventTypes = cloneBindings(value);
  }

  /** 根据当前绑定配置解析指针/滚轮事件所属动作（未匹配返回 `null`）。 */
  resolveAction(eventType: CameraEventType, modifier: KeyboardEventModifier | null = null): ControllerAction | null {
    if (!this._enableInputs) return null;
    if (this._enableLook && hasBinding(normalizeBindings(this._lookEventTypes), eventType, modifier)) {
      return "look";
    }
    if (this._enableTilt && hasBinding(normalizeBindings(this._tiltEventTypes), eventType, modifier)) {
      return "tilt";
    }
    if (this._enableRotate && hasBinding(normalizeBindings(this._rotateEventTypes), eventType, modifier)) {
      return "rotate";
    }
    if (this._enableZoom && hasBinding(normalizeBindings(this._zoomEventTypes), eventType, modifier)) {
      return "zoom";
    }
    return null;
  }

  /** 导出当前控制器配置载荷，用于发送至远端渲染服务。 */
  toConfigPayload(): ControllerConfigPayload {
    return {
      enableInputs: this._enableInputs,
      enableCollisionDetection: this._enableCollisionDetection,
      inertiaSpin: this._inertiaSpin,
      inertiaZoom: this._inertiaZoom,
      minimumZoomDistance: this._minimumZoomDistance,
      maximumZoomDistance: Number.isFinite(this._maximumZoomDistance) ? this._maximumZoomDistance : null,
      minimumCollisionTerrainHeight: this._minimumCollisionTerrainHeight,
      minimumTrackBallHeight: this._minimumTrackBallHeight,
      maximumMovementRatio: this._maximumMovementRatio,
      zoomFactor: this._zoomFactor,
    };
  }

  /** @internal */
  syncConfig(): void {
    if (!this.transport.hasOpenDc) return;
    this.transport.sendGeo({
      type: "geo-camera",
      operation: "controllerConfig",
      ...this.toConfigPayload(),
    });
  }

  /** @internal */
  attach(domElement: HTMLElement | null): void {
    this.detach();
    if (!domElement || typeof window === "undefined") return;
    this.el = domElement;
    this.listeningDom = true;
    window.addEventListener("pointerdown", this.onPointerDown, true);
    window.addEventListener("wheel", this.onWheel, { capture: true, passive: false });
    window.addEventListener("contextmenu", this.onContextMenu, true);
    this.syncConfig();
  }

  /** @internal */
  detach(): void {
    this.cancelActiveGesture();
    if (this.listeningDom && typeof window !== "undefined") {
      window.removeEventListener("pointerdown", this.onPointerDown, true);
      window.removeEventListener("wheel", this.onWheel, { capture: true });
      window.removeEventListener("contextmenu", this.onContextMenu, true);
    }
    this.listeningDom = false;
    this.el = null;
  }

  private clampUnit(value: number, name: string): number {
    if (!Number.isFinite(value) || value < 0 || value >= 1) {
      throw new GeoCloudError(`${name} must be in [0, 1)`, "InvalidArgument");
    }
    return value;
  }

  private outsideControlSurface(ev: Event): boolean {
    const t = ev.target;
    return !this.el || !(t instanceof Element) || !this.el.contains(t) || !!t.closest(".lil-gui, .stats-br");
  }

  private normalizePoint(ev: { clientX: number; clientY: number }): { nx: number; ny: number; width: number; height: number } {
    const r = this.el!.getBoundingClientRect();
    const w = Math.max(1, r.width);
    const h = Math.max(1, r.height);
    const size = { width: Math.round(w), height: Math.round(h) };
    this.viewportSize = size;
    return {
      nx: (ev.clientX - r.left) / w,
      ny: (ev.clientY - r.top) / h,
      ...size,
    };
  }

  private sendController(fields: Record<string, unknown>): void {
    if (!this.transport.hasOpenDc) return;
    this.transport.sendGeo({
      type: "geo-camera",
      operation: "controller",
      ...fields,
    });
  }

  private bindWindowMove(on: boolean): void {
    if (on === this.listeningMove || typeof window === "undefined") return;
    this.listeningMove = on;
    if (on) {
      window.addEventListener("pointermove", this.onPointerMove);
      window.addEventListener("pointerup", this.onPointerUp);
      window.addEventListener("pointercancel", this.onPointerUp);
    } else {
      window.removeEventListener("pointermove", this.onPointerMove);
      window.removeEventListener("pointerup", this.onPointerUp);
      window.removeEventListener("pointercancel", this.onPointerUp);
    }
  }

  private cancelActiveGesture(): void {
    if (this.raf && typeof cancelAnimationFrame === "function") {
      cancelAnimationFrame(this.raf);
    }
    this.raf = 0;
    this.pendingWheel = null;
    if (this.activeDrag) {
      this.sendController({ action: this.activeDrag.action, phase: "end", cancelled: true });
      this.activeDrag = null;
    }
    if (this.pinchState?.active) {
      this.sendController({ action: "pinch", phase: "end", cancelled: true });
    }
    this.pinchState = null;
    this.activeTouches.clear();
    this.bindWindowMove(false);
  }

  private onPointerDown = (ev: PointerEvent): void => {
    if (!this._enableInputs || this.outsideControlSurface(ev)) return;
    const mod = matchModifier(ev);
    if (mod === "multi") return;

    if (ev.pointerType === "touch") {
      const pt = this.normalizePoint(ev);
      this.activeTouches.set(ev.pointerId, { nx: pt.nx, ny: pt.ny });
      this.bindWindowMove(true);
      ev.preventDefault();
      if (this.activeTouches.size === 1) {
        const action = this.resolveAction(CameraEventType.LEFT_DRAG, mod);
        if (!action) return;
        this.activeDrag = {
          pointerId: ev.pointerId,
          action,
          nx: pt.nx,
          ny: pt.ny,
          prevNx: pt.nx,
          prevNy: pt.ny,
          dirty: false,
        };
        this.sendController({
          action,
          phase: "start",
          nx: pt.nx,
          ny: pt.ny,
          width: pt.width,
          height: pt.height,
          vfov: 45,
        });
      } else if (this.activeTouches.size === 2) {
        if (this.activeDrag) {
          this.sendController({ action: this.activeDrag.action, phase: "end", cancelled: false });
          this.activeDrag = null;
        }
        const zoomPinch = this._enableZoom && hasBinding(normalizeBindings(this._zoomEventTypes), CameraEventType.PINCH, mod);
        const tiltPinch = this._enableTilt && hasBinding(normalizeBindings(this._tiltEventTypes), CameraEventType.PINCH, mod);
        if (!zoomPinch && !tiltPinch) return;
        const metrics = this.computePinchMetrics(pt.width, pt.height);
        this.pinchState = {
          active: true,
          prevMidNx: metrics.midNx,
          prevMidNy: metrics.midNy,
          prevDistPx: metrics.distPx,
          midNx: metrics.midNx,
          midNy: metrics.midNy,
          distPx: metrics.distPx,
          dirty: false,
        };
        this.sendController({
          action: "pinch",
          phase: "start",
          nx: metrics.midNx,
          ny: metrics.midNy,
          width: pt.width,
          height: pt.height,
          vfov: 45,
        });
      }
      return;
    }

    if (this.activeDrag || this.pinchState?.active) return;
    let eventType: CameraEventType | null = null;
    if (ev.button === 0) eventType = CameraEventType.LEFT_DRAG;
    else if (ev.button === 1) eventType = CameraEventType.MIDDLE_DRAG;
    else if (ev.button === 2) eventType = CameraEventType.RIGHT_DRAG;
    if (eventType === null) return;

    const action = this.resolveAction(eventType, mod);
    if (!action) return;

    const pt = this.normalizePoint(ev);
    this.activeDrag = {
      pointerId: ev.pointerId,
      action,
      nx: pt.nx,
      ny: pt.ny,
      prevNx: pt.nx,
      prevNy: pt.ny,
      dirty: false,
    };
    this.pendingWheel = null;
    this.bindWindowMove(true);
    ev.preventDefault();
    this.sendController({
      action,
      phase: "start",
      nx: pt.nx,
      ny: pt.ny,
      width: pt.width,
      height: pt.height,
      vfov: 45,
    });
  };

  private onPointerMove = (ev: PointerEvent): void => {
    if (!this._enableInputs || !this.el) return;
    if (ev.pointerType === "touch") {
      if (!this.activeTouches.has(ev.pointerId)) return;
      const pt = this.normalizePoint(ev);
      this.activeTouches.set(ev.pointerId, { nx: pt.nx, ny: pt.ny });
      if (this.pinchState?.active && this.activeTouches.size >= 2) {
        const metrics = this.computePinchMetrics(pt.width, pt.height);
        this.pinchState.midNx = metrics.midNx;
        this.pinchState.midNy = metrics.midNy;
        this.pinchState.distPx = metrics.distPx;
        this.pinchState.dirty = true;
        this.scheduleFlush();
        return;
      }
    }

    if (!this.activeDrag || ev.pointerId !== this.activeDrag.pointerId) return;
    const pt = this.normalizePoint(ev);
    this.activeDrag.nx = pt.nx;
    this.activeDrag.ny = pt.ny;
    this.activeDrag.dirty = true;
    this.scheduleFlush();
  };

  private onPointerUp = (ev: PointerEvent): void => {
    const cancelled = ev.type === "pointercancel";
    if (ev.pointerType === "touch" && this.activeTouches.has(ev.pointerId)) {
      this.activeTouches.delete(ev.pointerId);
      if (this.pinchState?.active && this.activeTouches.size < 2) {
        if (this.pinchState.dirty && !cancelled) this.flushPinch();
        this.sendController({ action: "pinch", phase: "end", cancelled });
        this.pinchState = null;
      }
      if (this.activeDrag && ev.pointerId === this.activeDrag.pointerId) {
        if (this.activeDrag.dirty && !cancelled) this.flushDrag();
        this.sendController({ action: this.activeDrag.action, phase: "end", cancelled });
        this.activeDrag = null;
      }
      if (this.activeTouches.size === 0 && !this.activeDrag) this.bindWindowMove(false);
      return;
    }

    if (!this.activeDrag || ev.pointerId !== this.activeDrag.pointerId) return;
    if (this.activeDrag.dirty && !cancelled) this.flushDrag();
    this.sendController({ action: this.activeDrag.action, phase: "end", cancelled });
    this.activeDrag = null;
    this.bindWindowMove(false);
  };

  private onWheel = (ev: WheelEvent): void => {
    if (!this._enableInputs || this.outsideControlSurface(ev)) return;
    if (this.activeDrag || this.pinchState?.active) return;
    const mod = matchModifier(ev);
    if (mod === "multi") return;
    const action = this.resolveAction(CameraEventType.WHEEL, mod);
    if (!action) return;
    ev.preventDefault();
    const pt = this.normalizePoint(ev);
    const mode = ev.deltaMode;
    // 对齐 CesiumJS ScreenSpaceEventHandler.handleWheel 单位换算（pixel: 1, line: 40, page: 120）
    const pixelsPerUnit = mode === WheelEvent.DOM_DELTA_LINE ? 40 : mode === WheelEvent.DOM_DELTA_PAGE ? 120 : 1;
    const dy = ev.deltaY * pixelsPerUnit;
    this.pendingWheelAction = action;
    if (!this.pendingWheel) {
      this.pendingWheel = { nx: pt.nx, ny: pt.ny, deltaY: dy, width: pt.width, height: pt.height };
    } else {
      this.pendingWheel.nx = pt.nx;
      this.pendingWheel.ny = pt.ny;
      this.pendingWheel.deltaY += dy;
      this.pendingWheel.width = pt.width;
      this.pendingWheel.height = pt.height;
    }
    this.scheduleFlush();
  };

  private onContextMenu = (ev: Event): void => {
    if (!this._enableInputs || this.outsideControlSurface(ev)) return;
    ev.preventDefault();
  };

  private computePinchMetrics(width: number, height: number): { midNx: number; midNy: number; distPx: number } {
    const pts = Array.from(this.activeTouches.values());
    const a = pts[0];
    const b = pts[1];
    const dx = (b.nx - a.nx) * width;
    const dy = (b.ny - a.ny) * height;
    return {
      midNx: 0.5 * (a.nx + b.nx),
      midNy: 0.5 * (a.ny + b.ny),
      distPx: Math.max(1.0, Math.hypot(dx, dy)),
    };
  }

  private scheduleFlush(): void {
    if (this.raf || typeof requestAnimationFrame !== "function") return;
    this.raf = requestAnimationFrame(() => {
      this.raf = 0;
      if (this.pinchState?.dirty) this.flushPinch();
      if (this.activeDrag?.dirty) this.flushDrag();
      if (this.pendingWheel) this.flushWheel();
    });
  }

  private flushDrag(): void {
    const drag = this.activeDrag;
    if (!drag || !drag.dirty) return;
    drag.dirty = false;
    this.sendController({
      action: drag.action,
      phase: "move",
      nx: drag.nx,
      ny: drag.ny,
      prevNx: drag.prevNx,
      prevNy: drag.prevNy,
      width: this.viewportSize.width,
      height: this.viewportSize.height,
      vfov: 45,
    });
    drag.prevNx = drag.nx;
    drag.prevNy = drag.ny;
  }

  private flushPinch(): void {
    const p = this.pinchState;
    if (!p || !p.dirty) return;
    p.dirty = false;
    const zoomActive = this._enableZoom && hasBinding(normalizeBindings(this._zoomEventTypes), CameraEventType.PINCH, null);
    const tiltActive = this._enableTilt && hasBinding(normalizeBindings(this._tiltEventTypes), CameraEventType.PINCH, null);
    const ratio = p.prevDistPx > 1 ? Math.log(p.distPx / p.prevDistPx) : 0;
    const tiltDelta = tiltActive ? (p.midNy - p.prevMidNy) : 0;
    this.sendController({
      action: "pinch",
      phase: "pinch",
      nx: p.midNx,
      ny: p.midNy,
      prevNx: p.prevMidNx,
      prevNy: p.prevMidNy,
      delta: zoomActive ? ratio : 0,
      tiltDelta,
      width: this.viewportSize.width,
      height: this.viewportSize.height,
      vfov: 45,
    });
    p.prevMidNx = p.midNx;
    p.prevMidNy = p.midNy;
    p.prevDistPx = p.distPx;
  }

  private flushWheel(): void {
    const wheel = this.pendingWheel;
    this.pendingWheel = null;
    if (!wheel || wheel.deltaY === 0) return;
    // 对齐 CesiumJS CameraEventAggregator.listenToWheel: arcLength = 7.5 * toRadians(-deltaY)
    const wheelDelta = -wheel.deltaY;
    const arcLengthPx = 7.5 * ((wheelDelta * Math.PI) / 180);
    const normalizedDelta = arcLengthPx / Math.max(1, wheel.height);
    this.sendController({
      action: this.pendingWheelAction,
      phase: "wheel",
      nx: wheel.nx,
      ny: wheel.ny,
      delta: normalizedDelta,
      arcLengthPx,
      width: wheel.width,
      height: wheel.height,
      vfov: 45,
    });
  }
}
