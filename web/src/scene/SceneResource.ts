import type { ImageryLayer } from "./ImageryLayer.js";
import type { Terrain } from "./Terrain.js";

export type ResourceSource =
  | { url: string; path?: never; assetId?: never }
  | { path: string; url?: never; assetId?: never }
  | { assetId: number; url?: never; path?: never };
export type GlobeSource =
  | { url: string; assetId?: never; credit?: string }
  | { assetId: number; url?: never; credit?: string };

export type BaseLayerOption = false | ImageryLayer | Promise<ImageryLayer>;
export type TerrainOption = Terrain | Promise<Terrain>;

export type GlobeOptions = {
  baseLayer?: BaseLayerOption;
  terrain?: TerrainOption;
};

/** @internal */
export type GlobeWireOptions = {
  baseLayer?: boolean | GlobeSource;
  terrain?: boolean | GlobeSource;
};

/** 由单个 Viewer 拥有的服务端场景资源句柄。 */
export class SceneResource {
  private destroyed = false;
  private disposal: Promise<void> | null = null;

  constructor(
    readonly id: string,
    readonly kind: "globe",
    private readonly dispose: () => Promise<void>,
  ) {}

  isDestroyed(): boolean {
    return this.destroyed;
  }

  destroy(): Promise<void> {
    if (this.destroyed) return Promise.resolve();
    this.disposal ??= this.dispose()
      .then(() => { this.destroyed = true; })
      .finally(() => { this.disposal = null; });
    return this.disposal;
  }

  remove(): Promise<void> {
    return this.destroy();
  }

  /** @internal */
  retire(): void {
    this.destroyed = true;
  }
}
