import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";

function assertRange(name: string, value: number, min: number, max: number): number {
  if (typeof value !== "number" || !Number.isFinite(value) || value < min || value > max) {
    throw new GeoCloudError(`${name} must be a finite number in [${min}, ${max}]`, "InvalidArgument");
  }
  return value;
}

export class IntensityPostStage {
  private _enabled: boolean;
  private _intensity: number;

  constructor(
    private readonly name: string,
    enabled: boolean,
    intensity: number,
    private readonly onChange: () => void,
  ) {
    this._enabled = enabled;
    this._intensity = intensity;
  }

  get enabled(): boolean { return this._enabled; }
  set enabled(value: boolean) {
    const next = Boolean(value);
    if (this._enabled === next) return;
    this._enabled = next;
    this.onChange();
  }

  get intensity(): number { return this._intensity; }
  set intensity(value: number) {
    const next = assertRange(`${this.name}.intensity`, value, 0, 3);
    if (this._intensity === next) return;
    this._intensity = next;
    this.onChange();
  }
}

export class AutoExposureStage {
  private _enabled = true;
  private _exposureBias = 0.0;
  private _minExposure = 0.55;
  private _maxExposure = 1.35;

  constructor(private readonly onChange: () => void) {}

  get enabled(): boolean { return this._enabled; }
  set enabled(value: boolean) {
    const next = Boolean(value);
    if (this._enabled === next) return;
    this._enabled = next;
    this.onChange();
  }

  /** 手动曝光补偿（EV，范围 [-4, 4]）。 */
  get exposureBias(): number { return this._exposureBias; }
  set exposureBias(value: number) {
    const next = assertRange("autoExposure.exposureBias", value, -4, 4);
    if (this._exposureBias === next) return;
    this._exposureBias = next;
    this.onChange();
  }

  get minExposure(): number { return this._minExposure; }
  set minExposure(value: number) {
    const next = assertRange("autoExposure.minExposure", value, 0.2, 2.0);
    if (this._minExposure === next) return;
    this._minExposure = next;
    if (this._maxExposure < next) this._maxExposure = next;
    this.onChange();
  }

  get maxExposure(): number { return this._maxExposure; }
  set maxExposure(value: number) {
    const next = assertRange("autoExposure.maxExposure", value, 0.5, 4.0);
    if (next < this._minExposure) {
      throw new GeoCloudError("autoExposure.maxExposure must be >= minExposure", "InvalidArgument");
    }
    if (this._maxExposure === next) return;
    this._maxExposure = next;
    this.onChange();
  }
}

/** 服务端 HDR 后处理管线集合（对齐 CesiumJS `scene.postProcessStages`）。 */
export class PostProcessStages {
  readonly bloom: IntensityPostStage;
  readonly lightShafts: IntensityPostStage;
  readonly lensFlare: IntensityPostStage;
  readonly autoExposure: AutoExposureStage;

  constructor(onChange: () => void) {
    this.bloom = new IntensityPostStage("postProcessStages.bloom", true, 1.0, onChange);
    this.lightShafts = new IntensityPostStage("postProcessStages.lightShafts", true, 0.65, onChange);
    this.lensFlare = new IntensityPostStage("postProcessStages.lensFlare", true, 0.55, onChange);
    this.autoExposure = new AutoExposureStage(onChange);
  }

  add(_stage: unknown): never {
    throw new UnsupportedError("postProcessStages.add custom GLSL stage (use built-in bloom / lightShafts / lensFlare / autoExposure)");
  }
}
