export interface MoonOptions {
  /** 是否显示月球与实时月相（默认 `true`）。 */
  show?: boolean;
}

/** 月球渲染控制对象（对齐 CesiumJS `Moon`）。 */
export class Moon {
  private _show: boolean;
  private onChange?: () => void;

  constructor(options: MoonOptions = {}, onChange?: () => void) {
    this._show = options.show ?? true;
    this.onChange = onChange;
  }

  get show(): boolean { return this._show; }
  set show(value: boolean) {
    const next = Boolean(value);
    if (this._show === next) return;
    this._show = next;
    this.onChange?.();
  }

  /** @internal */
  bindSync(onChange: () => void): void {
    this.onChange = onChange;
  }
}
