import { GeoCloudError } from "../cloud/errors.js";
import type { GlobeSource } from "./SceneResource.js";

export interface ImagerySourceOptions {
  assetId?: number;
  credit?: string;
  alpha?: number;
}

export interface ImageryLayerBinding {
  index: number;
  id: string;
  name: string;
  alpha: number;
  visible?: boolean;
  setAlpha: (layer: ImageryLayer, alpha: number) => Promise<void>;
  setVisible: (layer: ImageryLayer, visible: boolean) => Promise<void>;
  dispose: (layer: ImageryLayer) => Promise<void>;
}

/** 影像图层描述与运行时句柄（对齐 CesiumJS `ImageryLayer`）。 */
export class ImageryLayer {
  private _index = -1;
  private _id = "";
  private _name = "";
  private _alpha: number;
  private _show = true;
  private destroyed = false;
  private disposal: Promise<void> | null = null;
  private binding: ImageryLayerBinding | null = null;

  private constructor(
    private readonly descriptor: GlobeSource | null,
    options: { alpha?: number } = {},
  ) {
    this._alpha = options.alpha ?? 1.0;
  }

  static fromWorldImagery(options: ImagerySourceOptions = {}): ImageryLayer {
    return new ImageryLayer({ assetId: options.assetId ?? 2, credit: options.credit }, options);
  }

  static fromIonAssetId(assetId: number, options: Omit<ImagerySourceOptions, "assetId"> = {}): ImageryLayer {
    return new ImageryLayer({ assetId, credit: options.credit }, options);
  }

  static fromUrl(url: string, options: { credit?: string; alpha?: number } = {}): ImageryLayer {
    return new ImageryLayer({ url, credit: options.credit }, options);
  }

  static async fromProviderAsync(
    layerOrPromise: ImageryLayer | Promise<ImageryLayer>,
    options: { credit?: string; alpha?: number } = {},
  ): Promise<ImageryLayer> {
    const resolved = await layerOrPromise;
    if (!(resolved instanceof ImageryLayer)) {
      throw new GeoCloudError(
        "ImageryLayer.fromProviderAsync expects an ImageryLayer instance or Promise<ImageryLayer>",
        "InvalidArgument",
      );
    }
    const src = resolved.toGlobeSource();
    if (!src) return resolved;
    return new ImageryLayer(
      { ...src, credit: options.credit ?? src.credit },
      { alpha: options.alpha ?? resolved.alpha },
    );
  }

  /** @internal */
  static fromRuntime(binding: ImageryLayerBinding): ImageryLayer {
    const layer = new ImageryLayer(null, { alpha: binding.alpha });
    layer.bind(binding);
    return layer;
  }

  /** @internal */
  bind(binding: ImageryLayerBinding): void {
    this.binding = binding;
    this._index = binding.index;
    this._id = binding.id;
    this._name = binding.name;
    this._alpha = binding.alpha;
    this._show = binding.visible ?? true;
    this.destroyed = false;
  }

  /** @internal */
  updateIndex(index: number): void {
    this._index = index;
    if (this.binding) this.binding.index = index;
  }

  /** @internal */
  retire(): void {
    this.destroyed = true;
    this.binding = null;
  }

  /** @internal */
  toGlobeSource(): GlobeSource | null {
    return this.descriptor ? { ...this.descriptor } : null;
  }

  get index(): number {
    return this._index;
  }

  get id(): string {
    return this._id;
  }

  get name(): string {
    return this._name;
  }

  get show(): boolean {
    return !this.destroyed && this._show;
  }

  set show(value: boolean) {
    void this.setShow(value);
  }

  async setShow(visible: boolean): Promise<void> {
    if (this.destroyed) throw new GeoCloudError("ImageryLayer has been destroyed", "InvalidState");
    if (typeof visible !== "boolean") {
      throw new GeoCloudError("ImageryLayer visibility must be a boolean", "InvalidArgument");
    }
    if (this.binding) {
      await this.binding.setVisible(this, visible);
    }
    this._show = visible;
  }

  get alpha(): number {
    return this._alpha;
  }

  set alpha(value: number) {
    void this.setAlpha(value);
  }

  async setAlpha(value: number): Promise<void> {
    if (this.destroyed) throw new GeoCloudError("ImageryLayer has been destroyed", "InvalidState");
    if (!Number.isFinite(value) || value < 0 || value > 1) {
      throw new GeoCloudError("ImageryLayer alpha must be in [0, 1]", "InvalidArgument");
    }
    if (this.binding) {
      await this.binding.setAlpha(this, value);
    }
    this._alpha = value;
  }

  isDestroyed(): boolean {
    return this.destroyed;
  }

  destroy(): Promise<void> {
    if (this.destroyed) return Promise.resolve();
    this.disposal ??= (async () => {
      if (this.binding) {
        const binding = this.binding;
        this.binding = null;
        await binding.dispose(this);
      }
      this.destroyed = true;
    })().finally(() => {
      this.disposal = null;
    });
    return this.disposal;
  }
}
