import { GeoCloudError } from "../cloud/errors.js";

export interface SkyAtmosphereOptions {
  /** 是否显示大气圈与近地蓝天散射（默认 `true`）。 */
  show?: boolean;
  /** 大气光照强度缩放（对齐 CesiumJS 默认 `50.0`）。 */
  atmosphereLightIntensity?: number;
  /** 色相偏移（`-1.0` 到 `1.0`，默认 `0.0`）。 */
  hueShift?: number;
  /** 饱和度偏移（`-1.0` 到 `1.0`，默认 `0.0`）。 */
  saturationShift?: number;
  /** 亮度偏移（`-1.0` 到 `1.0`，默认 `0.0`）。 */
  brightnessShift?: number;
}

/** 物理大气渲染控制对象（对齐 CesiumJS `SkyAtmosphere`）。 */
export class SkyAtmosphere {
  private _show: boolean;
  private _atmosphereLightIntensity: number;
  private _hueShift: number;
  private _saturationShift: number;
  private _brightnessShift: number;
  private onChange?: () => void;

  constructor(options: SkyAtmosphereOptions = {}, onChange?: () => void) {
    this._show = options.show ?? true;
    this._atmosphereLightIntensity = this.validateRange(
      options.atmosphereLightIntensity ?? 50.0, 0, 500, "atmosphereLightIntensity",
    );
    this._hueShift = this.validateRange(options.hueShift ?? 0.0, -1, 1, "hueShift");
    this._saturationShift = this.validateRange(options.saturationShift ?? 0.0, -1, 1, "saturationShift");
    this._brightnessShift = this.validateRange(options.brightnessShift ?? 0.0, -1, 1, "brightnessShift");
    this.onChange = onChange;
  }

  get show(): boolean { return this._show; }
  set show(value: boolean) {
    const next = Boolean(value);
    if (this._show === next) return;
    this._show = next;
    this.onChange?.();
  }

  get atmosphereLightIntensity(): number { return this._atmosphereLightIntensity; }
  set atmosphereLightIntensity(value: number) {
    const next = this.validateRange(value, 0, 500, "atmosphereLightIntensity");
    if (this._atmosphereLightIntensity === next) return;
    this._atmosphereLightIntensity = next;
    this.onChange?.();
  }

  get hueShift(): number { return this._hueShift; }
  set hueShift(value: number) {
    const next = this.validateRange(value, -1, 1, "hueShift");
    if (this._hueShift === next) return;
    this._hueShift = next;
    this.onChange?.();
  }

  get saturationShift(): number { return this._saturationShift; }
  set saturationShift(value: number) {
    const next = this.validateRange(value, -1, 1, "saturationShift");
    if (this._saturationShift === next) return;
    this._saturationShift = next;
    this.onChange?.();
  }

  get brightnessShift(): number { return this._brightnessShift; }
  set brightnessShift(value: number) {
    const next = this.validateRange(value, -1, 1, "brightnessShift");
    if (this._brightnessShift === next) return;
    this._brightnessShift = next;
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
