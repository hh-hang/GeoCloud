import { GeoCloudError } from "../cloud/errors.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { ImageryLayer } from "./ImageryLayer.js";

interface CatalogEntry {
  kind?: string;
  index?: number | null;
  id?: string;
  name?: string;
  opacity?: number;
  visible?: boolean;
}

/** 影像图层集合（对齐 CesiumJS `ImageryLayerCollection`）。 */
export class ImageryLayerCollection {
  private layers: ImageryLayer[] = [];
  private readonly runtimeResourceIds = new Map<ImageryLayer, string>();

  constructor(
    private readonly transport: SessionTransport,
    private readonly enqueue: <T>(action: () => Promise<T>) => Promise<T>,
  ) {}

  get length(): number {
    return this.layers.length;
  }

  get(index: number): ImageryLayer | undefined {
    return this.layers[index];
  }

  indexOf(layer: ImageryLayer): number {
    return this.layers.indexOf(layer);
  }

  contains(layer: ImageryLayer): boolean {
    return this.layers.includes(layer);
  }

  /** 向服务端同步当前地球已挂载影像清单，并更新集合内的运行时图层对象。 */
  refresh(): Promise<ImageryLayer[]> {
    return this.enqueue(async () => {
      const catalog = await this.transport.requestLayerCatalog();
      const raw = Array.isArray(catalog.layers) ? (catalog.layers as CatalogEntry[]) : [];
      const imagery = raw
        .filter((item) => item.kind === "imagery" && typeof item.index === "number")
        .sort((a, b) => (a.index ?? 0) - (b.index ?? 0));
      for (const old of this.layers) old.retire();
      this.runtimeResourceIds.clear();
      this.layers = imagery.map((entry, pos) => {
        const layerId = String(entry.id ?? `imagery-${pos}`);
        return ImageryLayer.fromRuntime({
          index: entry.index ?? pos,
          id: layerId,
          name: String(entry.name ?? layerId),
          alpha: typeof entry.opacity === "number" ? entry.opacity : 1.0,
          visible: typeof entry.visible === "boolean" ? entry.visible : true,
          setAlpha: (layer, alpha) => this.setLayerAlpha(layer, alpha),
          setVisible: (layer, visible) => this.setLayerVisible(layer, visible),
          dispose: (layer) => this.removeLayer(layer),
        });
      });
      return [...this.layers];
    });
  }

  async add(layer: ImageryLayer, index?: number): Promise<ImageryLayer> {
    if (!(layer instanceof ImageryLayer)) {
      throw new GeoCloudError("imageryLayers.add expects an ImageryLayer", "InvalidArgument");
    }
    if (layer.isDestroyed()) throw new GeoCloudError("ImageryLayer has been destroyed", "InvalidState");
    if (this.layers.includes(layer)) return layer;
    const source = layer.toGlobeSource();
    if (!source) throw new GeoCloudError("ImageryLayer has no provider source", "InvalidArgument");
    return this.enqueue(async () => {
      this.transport.assertOpen();
      this.transport.requireDc();

      let layerId = "";
      let runtimeId: string | undefined;
      if (typeof source.url === "string") {
        const absUrl = this.transport.absoluteAssetUrl(source.url);
        const resource = await this.transport.createRuntime("imagery", {
          url: absUrl,
          ...(source.credit ? { credit: source.credit } : {}),
        });
        layerId = resource.id;
        runtimeId = resource.id;
      } else {
        layerId = `imagery-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 7)}`;
      }

      try {
        await this.transport.requestLayerChange({
          operation: "addImagery",
          layerId,
          ...(runtimeId ? {} : { assetId: source.assetId, ...(source.credit ? { credit: source.credit } : {}) }),
          alpha: layer.alpha,
        });
        this.transport.assertOpen();
        const newIdx = this.layers.length;
        layer.bind({
          index: newIdx,
          id: layerId,
          name: layerId,
          alpha: layer.alpha,
          visible: true,
          setAlpha: (target, alpha) => this.setLayerAlpha(target, alpha),
          setVisible: (target, visible) => this.setLayerVisible(target, visible),
          dispose: (target) => this.removeLayer(target),
        });
        this.layers.push(layer);
        if (runtimeId) this.runtimeResourceIds.set(layer, runtimeId);
        if (typeof index === "number" && Number.isInteger(index) && index >= 0 && index < newIdx) {
          await this.transport.requestLayerChange({ operation: "move", from: newIdx, to: index });
          const [moved] = this.layers.splice(newIdx, 1);
          this.layers.splice(index, 0, moved);
          this.layers.forEach((item, pos) => item.updateIndex(pos));
        }
        return layer;
      } catch (error) {
        if (runtimeId) await this.transport.releaseRuntime(runtimeId).catch(() => undefined);
        throw error;
      }
    });
  }

  async addImageryProvider(
    provider: ImageryLayer | Promise<ImageryLayer>,
    index?: number,
  ): Promise<ImageryLayer> {
    const layer = await ImageryLayer.fromProviderAsync(provider);
    return this.add(layer, index);
  }

  async remove(layer: ImageryLayer, destroy = true): Promise<boolean> {
    if (!(layer instanceof ImageryLayer) || !this.layers.includes(layer)) return false;
    if (destroy) {
      await layer.destroy();
      return true;
    }
    await this.removeLayer(layer);
    return true;
  }

  /** 将指定图层在叠加栈中上移一层。 */
  raise(layer: ImageryLayer): Promise<void> {
    return this.move(layer, 1);
  }

  /** 将指定图层在叠加栈中下移一层。 */
  lower(layer: ImageryLayer): Promise<void> {
    return this.move(layer, -1);
  }

  /** @internal */
  async disposeAllRuntime(): Promise<void> {
    const ids = [...this.runtimeResourceIds.values()];
    this.retireAll();
    await Promise.all(ids.map((id) => this.transport.releaseRuntime(id).catch(() => undefined)));
  }

  /** @internal */
  retireAll(): void {
    for (const layer of this.layers) layer.retire();
    this.layers = [];
    this.runtimeResourceIds.clear();
  }

  private setLayerAlpha(layer: ImageryLayer, alpha: number): Promise<void> {
    return this.enqueue(async () => {
      const idx = this.layers.indexOf(layer);
      if (idx < 0) throw new GeoCloudError("ImageryLayer is not in collection", "InvalidState");
      await this.transport.requestLayerChange({ operation: "setOpacity", index: idx, opacity: alpha });
    });
  }

  private setLayerVisible(layer: ImageryLayer, visible: boolean): Promise<void> {
    return this.enqueue(async () => {
      if (!this.layers.includes(layer)) throw new GeoCloudError("ImageryLayer is not in collection", "InvalidState");
      await this.transport.requestLayerChange({ operation: "setImageryVisible", layerId: layer.id, visible });
    });
  }

  private removeLayer(layer: ImageryLayer): Promise<void> {
    return this.enqueue(async () => {
      const idx = this.layers.indexOf(layer);
      if (idx < 0) return;
      this.layers.splice(idx, 1);
      this.layers.forEach((item, pos) => item.updateIndex(pos));
      const runtimeId = this.runtimeResourceIds.get(layer);
      this.runtimeResourceIds.delete(layer);
      await this.transport.requestLayerChange({ operation: "removeImagery", layerId: layer.id }).catch(() => undefined);
      if (runtimeId) await this.transport.releaseRuntime(runtimeId).catch(() => undefined);
    });
  }

  private move(layer: ImageryLayer, delta: -1 | 1): Promise<void> {
    return this.enqueue(async () => {
      const from = this.layers.indexOf(layer);
      if (from < 0) throw new GeoCloudError("ImageryLayer is not in collection", "InvalidArgument");
      const to = from + delta;
      if (to < 0 || to >= this.layers.length) return;
      await this.transport.requestLayerChange({ operation: "move", from, to });
      const [moved] = this.layers.splice(from, 1);
      this.layers.splice(to, 0, moved);
      this.layers.forEach((item, index) => item.updateIndex(index));
    });
  }
}
