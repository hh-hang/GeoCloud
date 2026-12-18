import { GeoCloudError } from "../cloud/errors.js";

export interface CloudsOptions {
  /** 是否开启 3D 体积云与云影（默认 `true`）。 */
  show?: boolean;
  /** 程序化云量控制值（0~1，默认 `0.36`，不等同于天空覆盖百分比）。 */
  coverage?: number;
  /** 云体光学密度倍率（0~2，默认 `1.0`）。 */
  density?: number;
  /** 云底海拔高度（米，500~15000，默认 `2200`）。 */
  altitude?: number;
  /** 云层厚度（米，500~12000，默认 `3600`）。 */
  thickness?: number;
  /** 云层风速（米/秒，0~150，默认 `18`）。 */
  windSpeed?: number;
  /** 地表软云影强度（0~1，默认 `0.45`）。 */
  shadowStrength?: number;
}

function assertRange(name: string, value: number, min: number, max: number): number {
  if (typeof value !== "number" || !Number.isFinite(value) || value < min || value > max) {
    throw new GeoCloudError(`${name} must be a finite number in [${min}, ${max}]`, "InvalidArgument");
  }
  return value;
}

/** 服务端 3D 体积云与地表云影配置对象（挂于 `viewer.scene.clouds`）。 */
export class Clouds {
  private _show: boolean;
  private _coverage: number;
  private _density: number;
  private _altitude: number;
  private _thickness: number;
  private _windSpeed: number;
  private _shadowStrength: number;
  private onChange?: () => void;

  constructor(options: CloudsOptions = {}, onChange?: () => void) {
    this._show = options.show ?? true;
    this._coverage = options.coverage !== undefined ? assertRange("clouds.coverage", options.coverage, 0, 1) : 0.36;
    this._density = options.density !== undefined ? assertRange("clouds.density", options.density, 0, 2) : 1.0;
    this._altitude = options.altitude !== undefined ? assertRange("clouds.altitude", options.altitude, 500, 15000) : 2200;
    this._thickness = options.thickness !== undefined ? assertRange("clouds.thickness", options.thickness, 500, 12000) : 3600;
    this._windSpeed = options.windSpeed !== undefined ? assertRange("clouds.windSpeed", options.windSpeed, 0, 150) : 18;
    this._shadowStrength = options.shadowStrength !== undefined ? assertRange("clouds.shadowStrength", options.shadowStrength, 0, 1) : 0.45;
    this.onChange = onChange;
  }

  /** @internal */
  bindSync(onChange?: () => void): void {
    this.onChange = onChange;
  }

  get show(): boolean { return this._show; }
  set show(value: boolean) {
    const next = Boolean(value);
    if (this._show === next) return;
    this._show = next;
    this.onChange?.();
  }

  get coverage(): number { return this._coverage; }
  set coverage(value: number) {
    const next = assertRange("clouds.coverage", value, 0, 1);
    if (this._coverage === next) return;
    this._coverage = next;
    this.onChange?.();
  }

  get density(): number { return this._density; }
  set density(value: number) {
    const next = assertRange("clouds.density", value, 0, 2);
    if (this._density === next) return;
    this._density = next;
    this.onChange?.();
  }

  get altitude(): number { return this._altitude; }
  set altitude(value: number) {
    const next = assertRange("clouds.altitude", value, 500, 15000);
    if (this._altitude === next) return;
    this._altitude = next;
    this.onChange?.();
  }

  get thickness(): number { return this._thickness; }
  set thickness(value: number) {
    const next = assertRange("clouds.thickness", value, 500, 12000);
    if (this._thickness === next) return;
    this._thickness = next;
    this.onChange?.();
  }

  get windSpeed(): number { return this._windSpeed; }
  set windSpeed(value: number) {
    const next = assertRange("clouds.windSpeed", value, 0, 150);
    if (this._windSpeed === next) return;
    this._windSpeed = next;
    this.onChange?.();
  }

  get shadowStrength(): number { return this._shadowStrength; }
  set shadowStrength(value: number) {
    const next = assertRange("clouds.shadowStrength", value, 0, 1);
    if (this._shadowStrength === next) return;
    this._shadowStrength = next;
    this.onChange?.();
  }
}
