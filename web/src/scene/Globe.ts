import { UnsupportedError } from "../cloud/errors.js";

/** 地球表面对象（对齐 CesiumJS `scene.globe`）。 */
export class Globe {
  private _show = true;
  private _showGroundAtmosphere = true;
  private _enableLighting = true;

  constructor(private readonly onEnvChange?: () => void) {}

  /** 是否绘制地球表面。`false` 只藏椭球、地形和影像，已挂载的 3D Tiles 仍保留。 */
  get show(): boolean {
    return this._show;
  }

  set show(value: boolean) {
    const next = Boolean(value);
    if (this._show === next) return;
    this._show = next;
    this.onEnvChange?.();
  }

  get showGroundAtmosphere(): boolean {
    return this._showGroundAtmosphere;
  }

  set showGroundAtmosphere(value: boolean) {
    const next = Boolean(value);
    if (this._showGroundAtmosphere === next) return;
    this._showGroundAtmosphere = next;
    this.onEnvChange?.();
  }

  /** 是否启用真实昼夜太阳/天空/月光联动（默认开启；设为 `false` 切回全亮 GIS 模式）。 */
  get enableLighting(): boolean {
    return this._enableLighting;
  }

  set enableLighting(value: boolean) {
    const next = Boolean(value);
    if (this._enableLighting === next) return;
    this._enableLighting = next;
    this.onEnvChange?.();
  }

  pick(): never {
    throw new UnsupportedError("Globe.pick(ray) (use await viewer.scene.pick(new Cartesian2(x, y)))");
  }
}
