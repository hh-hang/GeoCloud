import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { Cartesian3 } from "../core/Cartesian3.js";
import type { ResourceSource } from "./SceneResource.js";
import { Tileset3D } from "./Tileset3D.js";
import type { BoundingSphere } from "./Tileset3D.js";

function parseBoundingSphere(raw: unknown): BoundingSphere | undefined {
  if (!raw || typeof raw !== "object") return undefined;
  const obj = raw as { center?: unknown; radius?: unknown };
  if (!Array.isArray(obj.center) || obj.center.length !== 3 || typeof obj.radius !== "number") return undefined;
  const [x, y, z] = obj.center.map(Number);
  if (![x, y, z, obj.radius].every(Number.isFinite) || obj.radius <= 0) return undefined;
  return { center: new Cartesian3(x, y, z), radius: obj.radius };
}

export interface PrimitiveCollectionHost {
  assertOpen(): void;
  getCurrentMode(): string;
  enqueue<T>(action: () => Promise<T>): Promise<T>;
}

/** 场景图元集合（对齐 CesiumJS `scene.primitives`）。 */
export class PrimitiveCollection {
  private items: Tileset3D[] = [];

  constructor(
    private readonly transport: SessionTransport,
    private readonly host: PrimitiveCollectionHost,
  ) {}

  get length(): number {
    return this.items.length;
  }

  get(index: number): Tileset3D | undefined {
    return this.items[index];
  }

  contains(primitive: unknown): boolean {
    return primitive instanceof Tileset3D && this.items.includes(primitive);
  }

  async add(primitive: Tileset3D): Promise<Tileset3D> {
    if (!(primitive instanceof Tileset3D)) {
      throw new UnsupportedError("Only Tileset3D primitives are currently supported in scene.primitives");
    }
    if (primitive.isDestroyed()) {
      throw new GeoCloudError("Tileset has been destroyed", "InvalidState");
    }
    if (this.items.includes(primitive)) return primitive;
    return this.host.enqueue(async () => {
      this.host.assertOpen();
      this.transport.requireDc();
      const desc = primitive.sourceDescriptor;
      if (desc.kind === "runtime") {
        return this.mountRuntimeTileset(primitive, desc.source);
      }
      return this.mountLayerTileset(primitive, desc.layerId);
    });
  }

  async remove(primitive: Tileset3D, destroy = true): Promise<boolean> {
    if (!(primitive instanceof Tileset3D)) return false;
    const exists = this.items.includes(primitive);
    if (!exists) return false;
    if (destroy) {
      await primitive.destroy();
      return true;
    }
    await this.unmount(primitive);
    return true;
  }

  async removeAll(): Promise<void> {
    for (const item of [...this.items]) {
      await item.destroy();
    }
  }

  /** @internal */
  async disposeAllRuntime(): Promise<void> {
    const existing = [...this.items];
    this.retireAll();
    await Promise.all(
      existing
        .filter((item) => item.id && item.sourceDescriptor.kind === "runtime")
        .map((item) => this.transport.releaseRuntime(item.id).catch(() => undefined)),
    );
  }

  /** @internal */
  retireAll(): void {
    for (const item of this.items) item.retire();
    this.items = [];
  }

  private normalizeSource(source: ResourceSource): ResourceSource {
    if ("url" in source && typeof source.url === "string") {
      return { url: this.transport.absoluteAssetUrl(source.url) };
    }
    if ("path" in source && typeof source.path === "string") {
      return { path: source.path };
    }
    if ("assetId" in source && Number.isInteger(source.assetId) && source.assetId > 0) {
      return { assetId: source.assetId };
    }
    throw new GeoCloudError("Resource source must be url, path, or assetId", "InvalidArgument");
  }

  private async mountRuntimeTileset(tileset: Tileset3D, source: ResourceSource): Promise<Tileset3D> {
    if (this.host.getCurrentMode() !== "globe") {
      const error = new UnsupportedError("3D Tiles requires a globe; call scene.createGlobe() first");
      tileset.failMount(error);
      throw error;
    }
    const resource = await this.transport.createRuntime("tileset", this.normalizeSource(source));
    try {
      const reply = await this.transport.requestLayerChange(
        { operation: "addTileset", layerId: resource.id },
        25000,
      );
      this.host.assertOpen();
      const offset = typeof reply.heightOffsetM === "number" ? reply.heightOffsetM : undefined;
      tileset.bind({
        id: resource.id,
        heightOffsetM: offset,
        visible: typeof reply.visible === "boolean" ? reply.visible : true,
        boundingSphere: parseBoundingSphere(reply.boundingSphere),
        setHeight: (metres) => this.host.enqueue(async () => {
          await this.transport.requestLayerChange({
            operation: "setHeightOffset",
            layerId: resource.id,
            heightOffsetM: metres,
          });
        }),
        setVisible: (visible) => this.host.enqueue(async () => {
          await this.transport.requestLayerChange({
            operation: "setTilesetVisible",
            layerId: resource.id,
            visible,
          });
        }),
        dispose: () => this.host.enqueue(async () => {
          await this.unmount(tileset, resource.id, true);
        }),
      });
      this.items.push(tileset);
      if (tileset.initialHeightOffset !== undefined) {
        await tileset.setHeightOffset(tileset.initialHeightOffset);
      }
      return tileset;
    } catch (error) {
      await this.transport.releaseRuntime(resource.id).catch(() => undefined);
      tileset.failMount(error);
      throw error;
    }
  }

  private async mountLayerTileset(tileset: Tileset3D, layerId: string): Promise<Tileset3D> {
    try {
      const reply = await this.transport.requestLayerChange({ operation: "addTileset", layerId }, 25000);
      this.host.assertOpen();
      const offset = typeof reply.heightOffsetM === "number" ? reply.heightOffsetM : undefined;
      tileset.bind({
        id: layerId,
        heightOffsetM: offset,
        visible: typeof reply.visible === "boolean" ? reply.visible : true,
        boundingSphere: parseBoundingSphere(reply.boundingSphere),
        setHeight: (metres) => this.host.enqueue(async () => {
          await this.transport.requestLayerChange({
            operation: "setHeightOffset",
            layerId,
            heightOffsetM: metres,
          });
        }),
        setVisible: (visible) => this.host.enqueue(async () => {
          await this.transport.requestLayerChange({
            operation: "setTilesetVisible",
            layerId,
            visible,
          });
        }),
        dispose: () => this.host.enqueue(async () => {
          await this.unmount(tileset, layerId, false);
        }),
      });
      this.items.push(tileset);
      if (tileset.initialHeightOffset !== undefined) {
        await tileset.setHeightOffset(tileset.initialHeightOffset);
      }
      return tileset;
    } catch (error) {
      tileset.failMount(error);
      throw error;
    }
  }

  private async unmount(tileset: Tileset3D, id = tileset.id, releaseRuntime = false): Promise<void> {
    const idx = this.items.indexOf(tileset);
    if (idx >= 0) this.items.splice(idx, 1);
    if (id) {
      await this.transport.requestLayerChange({ operation: "removeTileset", layerId: id });
      if (releaseRuntime) await this.transport.releaseRuntime(id);
    }
  }
}
