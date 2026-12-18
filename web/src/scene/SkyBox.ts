import { UnsupportedError } from "../cloud/errors.js";

export interface SkyBoxOptions {
  /** 是否显示星空与银河背景（默认 `true`）。 */
  show?: boolean;
  /** 暂不支持自定义六面体贴图（内置程序化物理星场与太阳圆盘）。 */
  sources?: unknown;
}

/** 天空盒控制对象（对齐 CesiumJS `SkyBox`）。 */
export class SkyBox {
  private _show: boolean;
  private onChange?: () => void;

  constructor(options: SkyBoxOptions = {}, onChange?: () => void) {
    if (options.sources !== undefined) {
      throw new UnsupportedError("SkyBox.sources (GeoCloud uses a built-in procedural starfield and sun disc)");
    }
    this._show = options.show ?? true;
    this.onChange = onChange;
  }

  get show(): boolean {
    return this._show;
  }

  set show(value: boolean) {
    const next = Boolean(value);
    if (this._show === next) return;
    this._show = next;
    this.onChange?.();
  }

  get sources(): undefined {
    return undefined;
  }

  set sources(_value: unknown) {
    throw new UnsupportedError("SkyBox.sources (GeoCloud uses a built-in procedural starfield and sun disc)");
  }

  /** @internal */
  bindSync(onChange: () => void): void {
    this.onChange = onChange;
  }
}
