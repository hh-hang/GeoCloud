import { GeoCloudError } from "../cloud/errors.js";

export interface FogOptions {
  /** 是否开启近地远景空气透视雾与高度雾（默认 `true`）。 */
  enabled?: boolean;
  /** 全局空气透视雾密度（对齐 CesiumJS 默认 `0.0006`）。 */
  density?: number;
  /** 贴地指数高度雾基准密度（默认 `0.00018`，`0` 为关闭高度雾）。 */
  heightFogDensity?: number;
  /** 指数高度雾随海拔衰减系数（1/米，默认 `0.0012`，越大越贴近山谷/海面）。 */
  heightFogFalloff?: number;
  /** 指数高度雾基准海拔（米，默认 `0`）。 */
  heightFogBaseHeight?: number;
  /** 指数高度雾最大不透明度上限（`[0, 0.95]`，默认 `0.62`）。 */
  heightFogMaxOpacity?: number;
}

/** 远景空气透视雾与指数高度雾控制对象（对齐 CesiumJS `Fog`）。 */
export class Fog {
  private _enabled: boolean;
  private _density: number;
  private _heightFogDensity: number;
  private _heightFogFalloff: number;
  private _heightFogBaseHeight: number;
  private _heightFogMaxOpacity: number;
  private onChange?: () => void;

  constructor(options: FogOptions = {}, onChange?: () => void) {
    this._enabled = options.enabled ?? true;
    this._density = this.validateRange(options.density ?? 0.0006, 0, 1, "Fog.density");
    this._heightFogDensity = this.validateRange(options.heightFogDensity ?? 0.00018, 0, 0.05, "Fog.heightFogDensity");
    this._heightFogFalloff = this.validateRange(options.heightFogFalloff ?? 0.0012, 1e-5, 0.1, "Fog.heightFogFalloff");
    this._heightFogBaseHeight = this.validateRange(options.heightFogBaseHeight ?? 0, -1000, 20000, "Fog.heightFogBaseHeight");
    this._heightFogMaxOpacity = this.validateRange(options.heightFogMaxOpacity ?? 0.62, 0, 0.95, "Fog.heightFogMaxOpacity");
    this.onChange = onChange;
  }

  get enabled(): boolean { return this._enabled; }
  set enabled(value: boolean) {
    const next = Boolean(value);
    if (this._enabled === next) return;
    this._enabled = next;
    this.onChange?.();
  }

  get density(): number { return this._density; }
  set density(value: number) {
    const next = this.validateRange(value, 0, 1, "Fog.density");
    if (this._density === next) return;
    this._density = next;
    this.onChange?.();
  }

  get heightFogDensity(): number { return this._heightFogDensity; }
  set heightFogDensity(value: number) {
    const next = this.validateRange(value, 0, 0.05, "Fog.heightFogDensity");
    if (this._heightFogDensity === next) return;
    this._heightFogDensity = next;
    this.onChange?.();
  }

  get heightFogFalloff(): number { return this._heightFogFalloff; }
  set heightFogFalloff(value: number) {
    const next = this.validateRange(value, 1e-5, 0.1, "Fog.heightFogFalloff");
    if (this._heightFogFalloff === next) return;
    this._heightFogFalloff = next;
    this.onChange?.();
  }

  get heightFogBaseHeight(): number { return this._heightFogBaseHeight; }
  set heightFogBaseHeight(value: number) {
    const next = this.validateRange(value, -1000, 20000, "Fog.heightFogBaseHeight");
    if (this._heightFogBaseHeight === next) return;
    this._heightFogBaseHeight = next;
    this.onChange?.();
  }

  get heightFogMaxOpacity(): number { return this._heightFogMaxOpacity; }
  set heightFogMaxOpacity(value: number) {
    const next = this.validateRange(value, 0, 0.95, "Fog.heightFogMaxOpacity");
    if (this._heightFogMaxOpacity === next) return;
    this._heightFogMaxOpacity = next;
    this.onChange?.();
  }

  /** @internal */
  bindSync(onChange: () => void): void {
    this.onChange = onChange;
  }

  private validateRange(value: number, min: number, max: number, name: string): number {
    if (!Number.isFinite(value) || value < min || value > max) {
      throw new GeoCloudError(`${name} must be finite and within [${min}, ${max}]`, "InvalidArgument");
    }
    return value;
  }
}
