import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";
import type { ResourceSource } from "./SceneResource.js";

export type TilesetSourceDescriptor =
  | { kind: "runtime"; source: ResourceSource }
  | { kind: "layer"; layerId: string };

export interface Tileset3DOptions {
  heightOffset?: number;
}

export interface BoundingSphere {
  center: { x: number; y: number; z: number };
  radius: number;
}

export interface TilesetMountBinding {
  id: string;
  heightOffsetM?: number;
  visible?: boolean;
  boundingSphere?: BoundingSphere;
  setHeight: (metres: number) => Promise<void>;
  setVisible: (visible: boolean) => Promise<void>;
  dispose: () => Promise<void>;
}

/** 3D Tiles 数据集代理对象（采用规避商标的通用命名，调用方式对齐 CesiumJS 异步工厂）。 */
export class Tileset3D {
  private resourceId = "";
  private _heightOffsetM: number | undefined;
  private _visible = true;
  private _boundingSphere: BoundingSphere | undefined;
  private _ready = false;
  private destroyed = false;
  private disposal: Promise<void> | null = null;
  private binding: TilesetMountBinding | null = null;
  private readyResolve!: (value: Tileset3D) => void;
  private readyReject!: (reason?: unknown) => void;
  readonly readyPromise: Promise<Tileset3D>;

  private constructor(
    private readonly descriptor: TilesetSourceDescriptor,
    private readonly requestedOffset?: number,
  ) {
    this._heightOffsetM = requestedOffset;
    this.readyPromise = new Promise<Tileset3D>((resolve, reject) => {
      this.readyResolve = resolve;
      this.readyReject = reject;
    });
    // 防止在挂载前发生销毁/失败时产生未捕获 rejection，调用方 await readyPromise 时仍可收到错误。
    this.readyPromise.catch(() => undefined);
  }

  static async fromUrl(url: string, options: Tileset3DOptions = {}): Promise<Tileset3D> {
    if (typeof url !== "string" || !url.trim()) {
      throw new GeoCloudError("Tileset3D.fromUrl requires a non-empty URL", "InvalidArgument");
    }
    return new Tileset3D({ kind: "runtime", source: { url } }, options.heightOffset);
  }

  static async fromPath(path: string, options: Tileset3DOptions = {}): Promise<Tileset3D> {
    if (typeof path !== "string" || !path.trim()) {
      throw new GeoCloudError("Tileset3D.fromPath requires a non-empty server path", "InvalidArgument");
    }
    return new Tileset3D({ kind: "runtime", source: { path } }, options.heightOffset);
  }

  /** 绑定当前已保存场景中预登记的运行时 3D Tiles 图层 ID（GeoCloud 场景目录扩展）。 */
  static async fromLayerId(layerId: string, options: Tileset3DOptions = {}): Promise<Tileset3D> {
    if (typeof layerId !== "string" || !layerId.trim()) {
      throw new GeoCloudError("Tileset3D.fromLayerId requires a non-empty layerId", "InvalidArgument");
    }
    return new Tileset3D({ kind: "layer", layerId }, options.heightOffset);
  }

  static async fromIonAssetId(assetId: number, options: Tileset3DOptions = {}): Promise<Tileset3D> {
    if (!Number.isInteger(assetId) || assetId < 1) {
      throw new GeoCloudError("Tileset3D.fromIonAssetId requires a positive integer assetId", "InvalidArgument");
    }
    return new Tileset3D({ kind: "runtime", source: { assetId } }, options.heightOffset);
  }

  get id(): string {
    return this.resourceId;
  }

  get heightOffset(): number | undefined {
    return this._heightOffsetM;
  }

  get boundingSphere(): BoundingSphere | undefined {
    return this._boundingSphere;
  }

  get ready(): boolean {
    return this._ready;
  }

  get show(): boolean {
    return !this.destroyed && this._visible;
  }

  set show(value: boolean) {
    void this.setShow(value);
  }

  async setShow(visible: boolean): Promise<void> {
    if (this.destroyed) throw new GeoCloudError("Tileset has been destroyed", "InvalidState");
    if (typeof visible !== "boolean") {
      throw new GeoCloudError("Tileset3D visibility must be a boolean", "InvalidArgument");
    }
    if (!this.binding) {
      throw new GeoCloudError("Tileset3D must be added to scene.primitives first", "InvalidState");
    }
    await this.binding.setVisible(visible);
    this._visible = visible;
  }

  isDestroyed(): boolean {
    return this.destroyed;
  }

  async setHeightOffset(metres: number): Promise<void> {
    if (this.destroyed) throw new GeoCloudError("Tileset has been destroyed", "InvalidState");
    if (!Number.isFinite(metres)) throw new GeoCloudError("heightOffset must be finite", "InvalidArgument");
    if (!this.binding) {
      throw new GeoCloudError("Tileset3D must be added to scene.primitives first", "InvalidState");
    }
    await this.binding.setHeight(metres);
    this._heightOffsetM = metres;
  }

  destroy(): Promise<void> {
    if (this.destroyed) return Promise.resolve();
    this.disposal ??= (async () => {
      if (this.binding) {
        const binding = this.binding;
        this.binding = null;
        await binding.dispose();
      }
      this.destroyed = true;
      this._ready = false;
    })().finally(() => {
      this.disposal = null;
    });
    return this.disposal;
  }

  /** @internal */
  get sourceDescriptor(): TilesetSourceDescriptor {
    return this.descriptor;
  }

  /** @internal */
  get initialHeightOffset(): number | undefined {
    return this.requestedOffset;
  }

  /** @internal */
  bind(binding: TilesetMountBinding): void {
    this.binding = binding;
    this.resourceId = binding.id;
    this._heightOffsetM = binding.heightOffsetM;
    this._visible = binding.visible ?? true;
    this._boundingSphere = binding.boundingSphere;
    this._ready = true;
    this.readyResolve(this);
  }

  /** @internal */
  failMount(error: unknown): void {
    this.readyReject(error);
  }

  /** @internal */
  retire(): void {
    this.destroyed = true;
    this._ready = false;
    this.binding = null;
  }
}
