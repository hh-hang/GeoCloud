import { GeoCloudError } from "../cloud/errors.js";
import { JulianDate } from "./JulianDate.js";

/** 默认初始 UTC 时间：2026-06-21T10:30:00Z（与服务端夏至上午默认光照对齐）。 */
export const DEFAULT_CLOCK_ISO8601 = "2026-06-21T10:30:00.000Z";

export interface ClockOptions {
  /** 当前仿真时间（默认 `2026-06-21T10:30:00.000Z`）。 */
  currentTime?: JulianDate;
  /** 时间流速倍率（秒/真实秒，支持负值回放，默认 `1`）。 */
  multiplier?: number;
  /** 是否自动推进时间（默认 `false`）。 */
  shouldAnimate?: boolean;
}

/** 仿真时钟控制器（对齐 CesiumJS `Clock`，驱动远端太阳、月球与星空自转）。 */
export class Clock {
  private _currentTime: JulianDate;
  private _multiplier: number;
  private _shouldAnimate: boolean;
  private onChange?: () => void;

  constructor(options: ClockOptions = {}, onChange?: () => void) {
    this._currentTime = options.currentTime
      ? JulianDate.clone(options.currentTime)
      : JulianDate.fromIso8601(DEFAULT_CLOCK_ISO8601);
    this._multiplier = this.validateMultiplier(options.multiplier ?? 1);
    this._shouldAnimate = options.shouldAnimate ?? false;
    this.onChange = onChange;
  }

  get currentTime(): JulianDate {
    return JulianDate.clone(this._currentTime);
  }
  set currentTime(value: JulianDate) {
    if (!(value instanceof JulianDate)) {
      throw new GeoCloudError("Clock.currentTime expects a JulianDate instance", "InvalidArgument");
    }
    this._currentTime = JulianDate.clone(value);
    this.onChange?.();
  }

  get multiplier(): number { return this._multiplier; }
  set multiplier(value: number) {
    const next = this.validateMultiplier(value);
    if (this._multiplier === next) return;
    this._multiplier = next;
    this.onChange?.();
  }

  get shouldAnimate(): boolean { return this._shouldAnimate; }
  set shouldAnimate(value: boolean) {
    const next = Boolean(value);
    if (this._shouldAnimate === next) return;
    this._shouldAnimate = next;
    this.onChange?.();
  }

  /** 手动向前推进 `deltaSeconds * multiplier` 秒并同步到远端。 */
  tick(deltaSeconds = 1): JulianDate {
    if (!Number.isFinite(deltaSeconds)) {
      throw new GeoCloudError("Clock.tick expects a finite deltaSeconds", "InvalidArgument");
    }
    if (this._shouldAnimate || deltaSeconds !== 0) {
      this._currentTime = JulianDate.addSeconds(this._currentTime, deltaSeconds * this._multiplier);
      this.onChange?.();
    }
    return this.currentTime;
  }

  /** @internal */
  bindSync(onChange: () => void): void {
    this.onChange = onChange;
  }

  private validateMultiplier(value: number): number {
    if (!Number.isFinite(value) || Math.abs(value) > 864000) {
      throw new GeoCloudError("Clock.multiplier must be finite and within [-864000, 864000]", "InvalidArgument");
    }
    return value;
  }
}
