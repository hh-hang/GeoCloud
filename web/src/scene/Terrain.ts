import type { GlobeSource } from "./SceneResource.js";

export interface TerrainSourceOptions {
  assetId?: number;
  credit?: string;
}

/** 全球地形描述对象（对标 CesiumJS `Terrain` 工厂风格）。 */
export class Terrain {
  private constructor(private readonly source: GlobeSource | null) {}

  static fromWorldTerrain(options: TerrainSourceOptions = {}): Terrain {
    return new Terrain({ assetId: options.assetId ?? 1, credit: options.credit });
  }

  static fromIonAssetId(assetId: number, options: Omit<TerrainSourceOptions, "assetId"> = {}): Terrain {
    return new Terrain({ assetId, credit: options.credit });
  }

  static fromUrl(url: string, options: { credit?: string } = {}): Terrain {
    return new Terrain({ url, credit: options.credit });
  }

  /** 回落到无高程起伏的标准 WGS84 参考椭球面。 */
  static fromEllipsoid(): Terrain {
    return new Terrain(null);
  }

  /** @internal */
  toGlobeSource(): GlobeSource | null {
    return this.source ? { ...this.source } : null;
  }
}
