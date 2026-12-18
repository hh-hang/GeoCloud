import { GeoCloudError } from "../cloud/errors.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { EntityCollection } from "./EntityCollection.js";

export type VectorRuntimeSource =
  | { url: string; path?: never; data?: never }
  | { path: string; url?: never; data?: never }
  | { data: Record<string, unknown>; url?: never; path?: never };

export type DataSourceDescriptor =
  | { kind: "layer"; layerId: string }
  | { kind: "runtime"; source: VectorRuntimeSource };

export interface GeoJsonDataSourceOptions {
  clampToGround?: boolean;
  name?: string;
}

export interface DataSourceBinding {
  id: string;
  setVisible: (visible: boolean) => Promise<void>;
  unmountOnly: () => Promise<void>;
  dispose: () => Promise<void>;
}

/** GeoJSON / 矢量数据源代理对象（对齐 CesiumJS `GeoJsonDataSource`）。 */
export class GeoJsonDataSource {
  readonly name: string;
  readonly entities = new EntityCollection("pending");
  readonly clampToGround: boolean | undefined;
  loadDiagnostics: Array<{ code?: string; message?: string; featureId?: string; index?: number }> = [];
  truncated = false;
  private _id = "";
  private _show = true;
  private _mounted = false;
  private destroyed = false;
  private disposal: Promise<void> | null = null;
  private binding: DataSourceBinding | null = null;

  private constructor(
    private readonly descriptor: DataSourceDescriptor,
    options: GeoJsonDataSourceOptions = {},
  ) {
    this._id = descriptor.kind === "layer" ? descriptor.layerId : "";
    this.clampToGround = options.clampToGround;
    this.name = options.name ?? (descriptor.kind === "layer"
      ? descriptor.layerId
      : "url" in descriptor.source && descriptor.source.url
        ? descriptor.source.url
        : "path" in descriptor.source && descriptor.source.path
          ? descriptor.source.path
          : "geojson");
  }

  /**
   * 异步创建动态 GeoJSON 数据源（支持 URL 字符串或内联 GeoJSON 对象），
   * 随后传入 `await viewer.dataSources.add(ds)` 加载至远端渲染场景。
   */
  static async load(
    data: string | Record<string, unknown>,
    options: GeoJsonDataSourceOptions = {},
  ): Promise<GeoJsonDataSource> {
    if (typeof data === "string") {
      if (!data.trim()) throw new GeoCloudError("GeoJsonDataSource.load requires a non-empty URL", "InvalidArgument");
      return new GeoJsonDataSource({ kind: "runtime", source: { url: data } }, options);
    }
    if (data && typeof data === "object" && !Array.isArray(data) && typeof data.type === "string") {
      return new GeoJsonDataSource({ kind: "runtime", source: { data } }, options);
    }
    throw new GeoCloudError("GeoJsonDataSource.load expects a URL string or GeoJSON object", "InvalidArgument");
  }

  /** 按服务端 ContentRoot 相对路径加载矢量文件（GeoJSON / Shapefile / GeoPackage）。 */
  static async fromPath(path: string, options: GeoJsonDataSourceOptions = {}): Promise<GeoJsonDataSource> {
    if (typeof path !== "string" || !path.trim()) {
      throw new GeoCloudError("GeoJsonDataSource.fromPath requires a non-empty path", "InvalidArgument");
    }
    return new GeoJsonDataSource({ kind: "runtime", source: { path } }, options);
  }

  /** 绑定已保存场景中预登记的矢量图层 ID（例如 `"features"`）。 */
  static async fromLayerId(layerId: string, options: GeoJsonDataSourceOptions = {}): Promise<GeoJsonDataSource> {
    if (typeof layerId !== "string" || !layerId.trim()) {
      throw new GeoCloudError("GeoJsonDataSource.fromLayerId requires a non-empty layerId", "InvalidArgument");
    }
    return new GeoJsonDataSource({ kind: "layer", layerId }, options);
  }

  /** @internal */
  get sourceDescriptor(): DataSourceDescriptor {
    return this.descriptor;
  }

  /** @internal */
  get runtimeBindingId(): string {
    return this._id;
  }

  get id(): string {
    return this._id;
  }

  get show(): boolean {
    return this._show;
  }

  set show(value: boolean) {
    void this.setShow(value);
  }

  async setShow(visible: boolean): Promise<void> {
    if (this.destroyed) throw new GeoCloudError("DataSource has been destroyed", "InvalidState");
    if (typeof visible !== "boolean") {
      throw new GeoCloudError("DataSource visibility must be a boolean", "InvalidArgument");
    }
    if (!this.binding || !this._mounted) throw new GeoCloudError("layer-removed", "layer-removed");
    await this.binding.setVisible(visible);
    this._show = visible;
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
        this._mounted = false;
        await binding.dispose();
      }
      this.destroyed = true;
    })().finally(() => {
      this.disposal = null;
    });
    return this.disposal;
  }

  /** @internal */
  bind(
    binding: DataSourceBinding,
    transport: SessionTransport,
    enqueue: <T>(action: () => Promise<T>) => Promise<T>,
  ): void {
    this.binding = binding;
    this._id = binding.id;
    this._mounted = true;
    this.entities.bind(transport, enqueue, binding.id);
  }

  /** @internal */
  ingest(reply: { entities?: unknown; diagnostics?: unknown; truncated?: unknown }): void {
    this.loadDiagnostics = Array.isArray(reply.diagnostics) ? reply.diagnostics : [];
    this.truncated = reply.truncated === true;
    const entities = Array.isArray(reply.entities)
      ? reply.entities.filter((item): item is Record<string, unknown> => !!item && typeof item === "object")
      : [];
    this.entities.replaceFromServer(entities);
  }

  /** @internal */
  markUnmounted(): void {
    this._mounted = false;
  }

  /** @internal */
  get currentBinding(): DataSourceBinding | null {
    return this.binding;
  }

  /** @internal */
  retire(): void {
    this.destroyed = true;
    this._mounted = false;
    this.binding = null;
    this.entities.clearLocal();
  }
}
