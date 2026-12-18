import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";
import type { ControlResult, SessionTransport } from "../cloud/SessionTransport.js";
import { Cartesian3 } from "../core/Cartesian3.js";
import { Cartographic } from "../core/Cartographic.js";
import { GeoMath } from "../core/GeoMath.js";
import type { HeadingPitchRange } from "../core/HeadingPitchRange.js";
import type { HeadingPitchRoll } from "../core/HeadingPitchRoll.js";

export interface CameraDestinationOptions {
  destination: Cartesian3 | Cartographic;
  orientation?: HeadingPitchRoll | { heading?: number; pitch?: number; roll?: number };
  duration?: number;
}

export interface CameraSnapshot {
  position: Cartesian3;
  positionCartographic: Cartographic;
  range: number;
}

export type CameraEventListener = (snapshot: CameraSnapshot) => void;

function cameraTimeout(durationSec: number): number {
  if (!(durationSec > 0)) return 5000;
  return Math.min(40000, durationSec * 1000 + 4000);
}

function requireDuration(duration: number | undefined): number {
  if (duration == null) return 0;
  if (!Number.isFinite(duration) || duration < 0 || duration > 30) {
    throw new GeoCloudError("flyTo duration must be between 0 and 30 seconds", "InvalidArgument");
  }
  return duration;
}

function toLonLatHeight(point: Cartesian3 | Cartographic): { lon: number; lat: number; heightM: number } {
  if (point instanceof Cartographic) {
    return {
      lon: GeoMath.toDegrees(point.longitude),
      lat: GeoMath.toDegrees(point.latitude),
      heightM: point.height,
    };
  }
  if (point && typeof point === "object" && "x" in point && "y" in point && "z" in point) {
    const c = Cartographic.fromCartesian(point);
    return {
      lon: GeoMath.toDegrees(c.longitude),
      lat: GeoMath.toDegrees(c.latitude),
      heightM: c.height,
    };
  }
  throw new GeoCloudError("Expected Cartesian3 or Cartographic destination", "InvalidArgument");
}

/** 相机控制器（对齐 CesiumJS `Camera` 接口风格）。 */
export class Camera {
  private _position: Cartesian3 | undefined;
  private _positionCartographic: Cartographic | undefined;
  private _range = 0;
  private readonly changedListeners = new Set<CameraEventListener>();

  readonly changed = {
    addEventListener: (listener: CameraEventListener): (() => void) => {
      this.changedListeners.add(listener);
      return () => { this.changedListeners.delete(listener); };
    },
    removeEventListener: (listener: CameraEventListener): boolean => this.changedListeners.delete(listener),
  };

  constructor(private readonly transport: SessionTransport) {}

  get position(): Cartesian3 | undefined {
    return this._position ? Cartesian3.clone(this._position) : undefined;
  }

  get positionCartographic(): Cartographic | undefined {
    return this._positionCartographic ? Cartographic.clone(this._positionCartographic) : undefined;
  }

  /** 飞到观察点。`true` 表示飞行结束，`false` 表示被新的相机命令或用户操作取消。 */
  async flyTo(options: CameraDestinationOptions): Promise<boolean> {
    const duration = requireDuration(options?.duration);
    const payload = this.destinationPayload("flyTo", options);
    if (duration > 0) payload.duration = duration;
    const result = await this.requestCamera(payload, cameraTimeout(duration));
    return result.phase !== "cancelled" && result.cancelled !== true;
  }

  async setView(options: CameraDestinationOptions): Promise<void> {
    if (options?.duration != null) throw new UnsupportedError("setView duration (use flyTo to animate)");
    await this.requestCamera(this.destinationPayload("setView", options), 5000);
  }

  async lookAt(target: Cartesian3 | Cartographic, offset?: HeadingPitchRange): Promise<void> {
    const { lon, lat, heightM } = toLonLatHeight(target);
    const payload: Record<string, unknown> = {
      operation: "lookAt",
      lon,
      lat,
      heightM,
    };
    if (offset) {
      if (Number.isFinite(offset.range) && offset.range > 0) payload.rangeM = offset.range;
      if (Number.isFinite(offset.heading)) payload.heading = offset.heading;
      if (Number.isFinite(offset.pitch)) payload.pitch = offset.pitch;
    }
    await this.requestCamera(payload, 5000);
  }

  async orbit(dYaw: number, dPitch: number): Promise<void> {
    this.transport.requireDc();
    this.transport.sendGeo({ type: "geo-camera", operation: "orbit", dYaw, dPitch });
  }

  async zoom(factor: number): Promise<void> {
    this.transport.requireDc();
    this.transport.sendGeo({ type: "geo-camera", operation: "zoom", factor });
  }

  async pan(eastM: number, northM: number): Promise<void> {
    this.transport.requireDc();
    this.transport.sendGeo({ type: "geo-camera", operation: "pan", eastM, northM });
  }

  /** @internal */
  async flyToTarget(
    target: { x: number; y: number; z: number },
    rangeM: number,
    options: { heading?: number; pitch?: number; duration?: number } = {},
  ): Promise<boolean> {
    const duration = requireDuration(options.duration);
    const c = Cartographic.fromCartesian(target);
    const payload: Record<string, unknown> = {
      operation: "flyTo",
      lon: GeoMath.toDegrees(c.longitude),
      lat: GeoMath.toDegrees(c.latitude),
      heightM: c.height,
      rangeM: Math.max(5, rangeM),
    };
    if (typeof options.heading === "number") payload.heading = options.heading;
    if (typeof options.pitch === "number") payload.pitch = options.pitch;
    if (duration > 0) payload.duration = duration;
    const result = await this.requestCamera(payload, cameraTimeout(duration));
    return result.phase !== "cancelled" && result.cancelled !== true;
  }

  /** @internal */
  syncTelemetry(raw: Record<string, unknown>): void {
    const eye = Array.isArray(raw.eye) ? raw.eye.map(Number) : null;
    if (!eye || eye.length !== 3 || !eye.every(Number.isFinite)) return;
    const nextPos = new Cartesian3(eye[0], eye[1], eye[2]);
    const moved = !this._position || Cartesian3.distance(this._position, nextPos) > 1e-3;
    this._position = nextPos;
    this._positionCartographic = Cartographic.fromCartesian(nextPos);
    if (typeof raw.rangeM === "number" && Number.isFinite(raw.rangeM)) this._range = raw.rangeM;
    if (!moved) return;

    const snapshot: CameraSnapshot = {
      position: Cartesian3.clone(nextPos),
      positionCartographic: Cartographic.clone(this._positionCartographic),
      range: this._range,
    };
    for (const listener of this.changedListeners) listener(snapshot);
    this.transport.emit("cameraChanged", {
      position: [nextPos.x, nextPos.y, nextPos.z],
      longitudeDeg: GeoMath.toDegrees(this._positionCartographic.longitude),
      latitudeDeg: GeoMath.toDegrees(this._positionCartographic.latitude),
      height: this._positionCartographic.height,
      rangeM: this._range,
    });
  }

  /** @internal */
  resetTelemetry(): void {
    this._position = undefined;
    this._positionCartographic = undefined;
    this._range = 0;
  }

  private destinationPayload(operation: "flyTo" | "setView", options: CameraDestinationOptions): Record<string, unknown> {
    if (!options || typeof options !== "object" || !("destination" in options)) {
      throw new GeoCloudError("camera options require a destination", "InvalidArgument");
    }
    const { lon, lat, heightM } = toLonLatHeight(options.destination);
    const rangeM = heightM > 0 ? heightM : 1200;
    const payload: Record<string, unknown> = {
      operation,
      lon,
      lat,
      heightM: 0,
      rangeM,
    };
    if (options.orientation) {
      const { heading, pitch, roll } = options.orientation;
      if (typeof heading === "number") payload.heading = heading;
      if (typeof pitch === "number") payload.pitch = pitch;
      if (typeof roll === "number") payload.roll = roll;
    }
    return payload;
  }

  private requestCamera(payload: Record<string, unknown>, timeoutMs: number): Promise<ControlResult> {
    this.transport.requireDc();
    return this.transport.requestControl<ControlResult>("geo-camera", payload, timeoutMs);
  }
}
