import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { CustomDataSource } from "./CustomDataSource.js";
import { GeoJsonDataSource } from "./GeoJsonDataSource.js";

type AnyDataSource = GeoJsonDataSource | CustomDataSource;

/** 数据源集合（对齐 CesiumJS `viewer.dataSources`）。 */
export class DataSourceCollection {
  private items: AnyDataSource[] = [];

  constructor(
    private readonly transport: SessionTransport,
    private readonly enqueue: <T>(action: () => Promise<T>) => Promise<T>,
  ) {}

  get length(): number {
    return this.items.length;
  }

  get(index: number): AnyDataSource | undefined {
    return this.items[index];
  }

  getByName(name: string): AnyDataSource[] {
    return this.items.filter((item) => item.name === name);
  }

  contains(dataSource: unknown): boolean {
    return (dataSource instanceof GeoJsonDataSource || dataSource instanceof CustomDataSource) && this.items.includes(dataSource);
  }

  async add(dataSource: AnyDataSource): Promise<AnyDataSource> {
    if (!(dataSource instanceof GeoJsonDataSource || dataSource instanceof CustomDataSource)) {
      throw new UnsupportedError("dataSources.add expects a GeoJsonDataSource or CustomDataSource");
    }
    if (dataSource instanceof CustomDataSource) {
      if (dataSource.isDestroyed()) throw new GeoCloudError("DataSource has been destroyed", "InvalidState");
      if (this.items.includes(dataSource)) return dataSource;
      return this.enqueue(async () => {
        this.transport.assertOpen();
        this.transport.requireDc();
        dataSource.entities.bind(this.transport, this.enqueue, dataSource.entities.collectionId);
        await this.transport.requestEntity({ operation: "mountCollection", collectionId: dataSource.entities.collectionId });
        dataSource.attachDispose(async () => {
          const idx = this.items.indexOf(dataSource);
          if (idx >= 0) this.items.splice(idx, 1);
          await this.transport.requestEntity({ operation: "removeCollection", collectionId: dataSource.entities.collectionId }).catch(() => undefined);
        });
        this.items.push(dataSource);
        return dataSource;
      });
    }
    if (dataSource.isDestroyed()) {
      throw new GeoCloudError("DataSource has been destroyed", "InvalidState");
    }
    if (this.items.includes(dataSource)) return dataSource;
    return this.enqueue(async () => {
      this.transport.assertOpen();
      this.transport.requireDc();

      if (dataSource.currentBinding) {
        const layerId = dataSource.currentBinding.id;
        const op = dataSource.sourceDescriptor.kind === "runtime" ? "addVector" : "add";
        const reply = await this.transport.requestLayerChange({ operation: op, layerId, ...this.clampField(dataSource) });
        dataSource.bind(dataSource.currentBinding, this.transport, this.enqueue);
        dataSource.ingest(reply);
        this.items.push(dataSource);
        return dataSource;
      }

      const desc = dataSource.sourceDescriptor;
      if (desc.kind === "layer") {
        const layerId = desc.layerId;
        const reply = await this.transport.requestLayerChange({ operation: "add", layerId });
        dataSource.bind({
          id: layerId,
          setVisible: (visible) => this.enqueue(async () => {
            await this.transport.requestLayerChange({ operation: "setVisible", layerId, visible });
          }),
          unmountOnly: () => this.enqueue(async () => {
            await this.unmount(dataSource, layerId);
          }),
          dispose: () => this.enqueue(async () => {
            await this.unmount(dataSource, layerId);
          }),
        }, this.transport, this.enqueue);
        dataSource.ingest(reply);
        this.items.push(dataSource);
        return dataSource;
      }

      const src = "url" in desc.source && typeof desc.source.url === "string"
        ? { url: this.transport.absoluteAssetUrl(desc.source.url) }
        : desc.source;
      const resource = await this.transport.createRuntime("vector", src);
      try {
        const reply = await this.transport.requestLayerChange({
          operation: "addVector",
          layerId: resource.id,
          ...this.clampField(dataSource),
        }, 15000);
        this.transport.assertOpen();
        dataSource.bind({
          id: resource.id,
          setVisible: (visible) => this.enqueue(async () => {
            await this.transport.requestLayerChange({ operation: "setVisible", layerId: resource.id, visible });
          }),
          unmountOnly: () => this.enqueue(async () => {
            await this.unmount(dataSource, resource.id);
          }),
          dispose: () => this.enqueue(async () => {
            const idx = this.items.indexOf(dataSource);
            if (idx >= 0) this.items.splice(idx, 1);
            await this.transport.requestLayerChange({ operation: "removeVector", layerId: resource.id }).catch(() => undefined);
            await this.transport.releaseRuntime(resource.id).catch(() => undefined);
          }),
        }, this.transport, this.enqueue);
        dataSource.ingest(reply);
        this.items.push(dataSource);
        return dataSource;
      } catch (error) {
        await this.transport.releaseRuntime(resource.id).catch(() => undefined);
        throw error;
      }
    });
  }

  async remove(dataSource: AnyDataSource, destroy = false): Promise<boolean> {
    if (!(dataSource instanceof GeoJsonDataSource || dataSource instanceof CustomDataSource)) return false;
    if (!this.items.includes(dataSource)) return false;
    if (dataSource instanceof CustomDataSource) {
      if (destroy) {
        await dataSource.destroy();
        return true;
      }
      const idx = this.items.indexOf(dataSource);
      if (idx >= 0) this.items.splice(idx, 1);
      await this.transport.requestEntity({ operation: "removeCollection", collectionId: dataSource.entities.collectionId }).catch(() => undefined);
      dataSource.retire();
      return true;
    }
    if (destroy) {
      await dataSource.destroy();
      return true;
    }
    if (dataSource.currentBinding) {
      dataSource.markUnmounted();
      await dataSource.currentBinding.unmountOnly();
    }
    return true;
  }

  async removeAll(destroy = false): Promise<void> {
    for (const item of [...this.items]) {
      await this.remove(item, destroy);
    }
  }

  /** @internal */
  async disposeAllRuntime(): Promise<void> {
    const existing = [...this.items];
    this.retireAll();
    await Promise.all(
      existing
        .filter((item): item is GeoJsonDataSource => item instanceof GeoJsonDataSource && item.sourceDescriptor.kind === "runtime")
        .map((item) => this.transport.releaseRuntime(item.id).catch(() => undefined)),
    );
  }

  /** @internal */
  retireAll(): void {
    for (const item of this.items) item.retire();
    this.items = [];
  }

  private clampField(dataSource: GeoJsonDataSource): { clampToGround?: boolean } {
    return dataSource.clampToGround === undefined ? {} : { clampToGround: dataSource.clampToGround };
  }

  private async unmount(dataSource: GeoJsonDataSource, layerId: string): Promise<void> {
    const idx = this.items.indexOf(dataSource);
    if (idx >= 0) this.items.splice(idx, 1);
    await this.transport.requestLayerChange({ operation: "remove", layerId });
  }
}
