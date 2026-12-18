import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { Cartesian3 } from "../core/Cartesian3.js";
import { Cartographic } from "../core/Cartographic.js";
import { Color } from "../core/Color.js";
import { GeoMath } from "../core/GeoMath.js";
import { Rectangle } from "../core/Rectangle.js";

export type HeightMode = "absolute" | "clampToGround" | "relativeToGround";
export type WidthUnit = "metres" | "pixels";
type PositionInput = Cartesian3 | Cartographic;
type ColorInput = Color | string | { color?: Color | string; alpha?: number };

export interface EntityPointGraphics { pixelSize?: number; color?: ColorInput }
export interface EntityLabelGraphics {
  text: string;
  font?: string;
  fillColor?: ColorInput;
  outlineColor?: ColorInput;
}
export interface EntityPolylineGraphics {
  positions: PositionInput[];
  width?: number;
  widthUnit?: WidthUnit;
  material?: ColorInput;
}
export interface EntityPolygonGraphics {
  hierarchy: { positions: PositionInput[]; holes?: PositionInput[][] };
  material?: ColorInput;
  outline?: boolean;
  outlineColor?: ColorInput;
  outlineWidth?: number;
  outlineWidthUnit?: WidthUnit;
  extrudedHeight?: number;
  fill?: boolean;
  granularity?: number;
  perPositionHeight?: boolean;
  classificationType?: unknown;
  arcType?: unknown;
  closeTop?: boolean;
  closeBottom?: boolean;
  shadows?: unknown;
}
export interface EntitySurfaceGraphics {
  material?: ColorInput;
  outline?: boolean;
  outlineColor?: ColorInput;
  outlineWidth?: number;
  outlineWidthUnit?: WidthUnit;
  fill?: boolean;
  granularity?: number;
  shadows?: unknown;
  distanceDisplayCondition?: unknown;
  classificationType?: unknown;
}
export interface EntityRectangleGraphics extends EntitySurfaceGraphics {
  coordinates: Rectangle | { west: number; south: number; east: number; north: number };
  height?: number;
  extrudedHeight?: number;
  rotation?: number;
}
export interface EntityEllipseGraphics extends EntitySurfaceGraphics {
  semiMajorAxis: number;
  semiMinorAxis: number;
  height?: number;
  extrudedHeight?: number;
  rotation?: number;
  numberOfVerticalLines?: number;
}
export interface EntityCircleGraphics extends EntitySurfaceGraphics {
  radius: number;
  height?: number;
  extrudedHeight?: number;
}
export interface EntityBoxGraphics extends EntitySurfaceGraphics {
  dimensions: Cartesian3 | { x: number; y: number; z: number };
}
export interface EntityCylinderGraphics extends EntitySurfaceGraphics {
  length: number;
  topRadius: number;
  bottomRadius: number;
  slices?: number;
}
export interface EntityEllipsoidGraphics extends EntitySurfaceGraphics {
  radii: Cartesian3 | { x: number; y: number; z: number };
  stackPartitions?: number;
  slicePartitions?: number;
  subdivisions?: number;
}
export interface EntityModelGraphics {
  url?: string;
  path?: string;
  resourceId?: string;
  runAnimations?: boolean;
  animations?: unknown;
}

export interface EntityDescription {
  id?: string;
  name?: string;
  show?: boolean;
  properties?: Record<string, unknown>;
  position?: PositionInput;
  point?: EntityPointGraphics;
  billboard?: EntityPointGraphics & { image?: string };
  label?: EntityLabelGraphics;
  polyline?: EntityPolylineGraphics;
  polygon?: EntityPolygonGraphics;
  rectangle?: EntityRectangleGraphics;
  ellipse?: EntityEllipseGraphics;
  circle?: EntityCircleGraphics;
  box?: EntityBoxGraphics;
  cylinder?: EntityCylinderGraphics;
  ellipsoid?: EntityEllipsoidGraphics;
  model?: EntityModelGraphics;
  orientation?: { heading?: number; pitch?: number; roll?: number };
  scale?: Cartesian3 | { x?: number; y?: number; z?: number } | number;
  heightMode?: HeightMode;
  /** 服务端摘要里的填充色或点颜色。用于修改已加载要素。 */
  color?: ColorInput;
  opacity?: number;
}

export interface EntityBatchResult {
  ok: boolean;
  partial: boolean;
  results: Array<{ index: number; ok: boolean; phase?: string; id?: string; error?: string }>;
}

type CollectionListener = (event: { type: "added" | "removed" | "changed"; entity: Entity }) => void;

function hexColor(color: Color): string {
  const channel = (value: number) => Math.round(Math.min(1, Math.max(0, value)) * 255).toString(16).padStart(2, "0");
  return `#${channel(color.red)}${channel(color.green)}${channel(color.blue)}`;
}

function wireColor(input: ColorInput | undefined): unknown {
  if (input == null) return undefined;
  if (input instanceof Color) return { color: hexColor(input), alpha: input.alpha };
  if (typeof input === "string") return input;
  const color = input.color instanceof Color ? hexColor(input.color) : input.color;
  return { color, alpha: input.alpha ?? (input.color instanceof Color ? input.color.alpha : 1) };
}

function wirePosition(input: PositionInput): { lon: number; lat: number; height: number } {
  const cartographic = input instanceof Cartesian3 ? Cartographic.fromCartesian(input) : input;
  const lon = GeoMath.toDegrees(cartographic.longitude);
  const lat = GeoMath.toDegrees(cartographic.latitude);
  if (!Number.isFinite(lon) || !Number.isFinite(lat) || !Number.isFinite(cartographic.height)) {
    throw new GeoCloudError("Entity position must be finite", "InvalidArgument");
  }
  return { lon, lat, height: cartographic.height };
}

function rejectModelAnimation(model: EntityModelGraphics | undefined): void {
  if (model && (model.runAnimations || model.animations != null)) {
    throw new UnsupportedError("model animation (static glTF placement only)");
  }
}

const unsupportedGeometryKeys = ["granularity", "shadows", "distanceDisplayCondition", "classificationType", "arcType", "closeTop", "closeBottom", "numberOfVerticalLines", "slices", "stackPartitions", "slicePartitions", "subdivisions", "perPositionHeight"] as const;

function rejectUnsupportedGeometry(graphic: object | undefined): void {
  if (!graphic) return;
  const record = graphic as Record<string, unknown>;
  for (const key of unsupportedGeometryKeys) {
    if (record[key] != null) throw new UnsupportedError(`${key} (not available on cloud entities)`);
  }
}

function wireVec3(value: Cartesian3 | { x?: number; y?: number; z?: number }, code: string): { x: number; y: number; z: number } {
  const vec = value instanceof Cartesian3 ? { x: value.x, y: value.y, z: value.z } : { x: value.x ?? 0, y: value.y ?? 0, z: value.z ?? 0 };
  if (![vec.x, vec.y, vec.z].every((item) => Number.isFinite(item) && item > 0 && item <= 1e7)) {
    throw new GeoCloudError(code, "InvalidArgument");
  }
  return vec;
}

function wireSurface(graphic: EntitySurfaceGraphics): Record<string, unknown> {
  rejectUnsupportedGeometry(graphic);
  return {
    material: wireColor(graphic.material),
    outline: graphic.outline,
    outlineColor: wireColor(graphic.outlineColor),
    outlineWidth: graphic.outlineWidth,
    outlineWidthUnit: graphic.outlineWidthUnit ?? "pixels",
    fill: graphic.fill,
  };
}

export function entityToWire(description: EntityDescription, collectionId: string): Record<string, unknown> {
  if (description.billboard?.image) {
    throw new UnsupportedError("billboard.image (server image billboards are not available)");
  }
  rejectModelAnimation(description.model);
  rejectUnsupportedGeometry(description.polygon);
  rejectUnsupportedGeometry(description.rectangle);
  rejectUnsupportedGeometry(description.ellipse);
  rejectUnsupportedGeometry(description.circle);
  rejectUnsupportedGeometry(description.box);
  rejectUnsupportedGeometry(description.cylinder);
  rejectUnsupportedGeometry(description.ellipsoid);
  const summary = description as EntityDescription & { kind?: string; modelDatasetId?: string };
  const graphics = [description.point, description.billboard, description.polyline, description.polygon, description.rectangle, description.ellipse, description.circle, description.box, description.cylinder, description.ellipsoid, description.model].filter(Boolean).length
    + (description.label ? 1 : 0);
  if ((description.ellipse || description.circle || description.box || description.cylinder || description.ellipsoid) && !description.position) {
    throw new GeoCloudError("This geometry requires a position", "InvalidArgument");
  }
  if (graphics === 0 && typeof summary.kind !== "string") {
    throw new GeoCloudError("Entity requires point, billboard, label, polyline, polygon, or model graphics", "InvalidArgument");
  }
  const shapeCount = [description.point, description.billboard, description.polyline, description.polygon, description.rectangle, description.ellipse, description.circle, description.box, description.cylinder, description.ellipsoid, description.model].filter(Boolean).length;
  if (shapeCount > 1) {
    throw new GeoCloudError("An entity accepts one geometry graphic", "InvalidArgument");
  }
  const wire: Record<string, unknown> = { collectionId, show: description.show !== false };
  if (description.id) wire.id = description.id;
  if (description.name) wire.name = description.name;
  if (description.properties) wire.properties = description.properties;
  if (description.heightMode) wire.heightMode = description.heightMode;
  if (description.position) wire.position = wirePosition(description.position);
  if (description.point) wire.point = { pixelSize: description.point.pixelSize ?? 12, color: wireColor(description.point.color) ?? "#ffcc00" };
  if (description.billboard) wire.billboard = { pixelSize: description.billboard.pixelSize ?? 12, color: wireColor(description.billboard.color) ?? "#ffcc00" };
  if (description.label) {
    wire.label = {
      text: description.label.text,
      font: description.label.font,
      fillColor: wireColor(description.label.fillColor),
      outlineColor: wireColor(description.label.outlineColor),
    };
  }
  if (description.polyline) {
    wire.polyline = {
      positions: description.polyline.positions.map(wirePosition),
      width: description.polyline.width,
      widthUnit: description.polyline.widthUnit ?? "pixels",
      material: wireColor(description.polyline.material),
    };
  }
  if (description.polygon) {
    wire.polygon = {
      hierarchy: {
        positions: description.polygon.hierarchy.positions.map(wirePosition),
        holes: (description.polygon.hierarchy.holes ?? []).map((hole) => hole.map(wirePosition)),
      },
      material: wireColor(description.polygon.material),
      outline: description.polygon.outline,
      outlineColor: wireColor(description.polygon.outlineColor),
      outlineWidth: description.polygon.outlineWidth,
      outlineWidthUnit: description.polygon.outlineWidthUnit ?? "pixels",
      extrudedHeight: description.polygon.extrudedHeight,
      fill: description.polygon.fill,
    };
  }
  if (description.rectangle) {
    const coordinates = description.rectangle.coordinates;
    const west = GeoMath.toDegrees(coordinates.west);
    const south = GeoMath.toDegrees(coordinates.south);
    const east = GeoMath.toDegrees(coordinates.east);
    const north = GeoMath.toDegrees(coordinates.north);
    if (![west, south, east, north].every(Number.isFinite)) throw new GeoCloudError("Rectangle coordinates must be finite", "InvalidArgument");
    wire.rectangle = {
      ...wireSurface(description.rectangle),
      coordinates: { west, south, east, north },
      height: description.rectangle.height,
      extrudedHeight: description.rectangle.extrudedHeight,
      rotation: description.rectangle.rotation,
    };
  }
  if (description.ellipse) {
    wire.ellipse = {
      ...wireSurface(description.ellipse),
      semiMajorAxis: description.ellipse.semiMajorAxis,
      semiMinorAxis: description.ellipse.semiMinorAxis,
      height: description.ellipse.height,
      extrudedHeight: description.ellipse.extrudedHeight,
      rotation: description.ellipse.rotation,
    };
  }
  if (description.circle) {
    wire.circle = {
      ...wireSurface(description.circle),
      radius: description.circle.radius,
      height: description.circle.height,
      extrudedHeight: description.circle.extrudedHeight,
    };
  }
  if (description.box) {
    wire.box = { ...wireSurface(description.box), dimensions: wireVec3(description.box.dimensions, "Box dimensions must be positive metres") };
  }
  if (description.cylinder) {
    const { length, topRadius, bottomRadius } = description.cylinder;
    if (!Number.isFinite(length) || length <= 0 || length > 1e7 || !Number.isFinite(topRadius) || !Number.isFinite(bottomRadius) ||
        topRadius < 0 || bottomRadius < 0 || topRadius > 1e7 || bottomRadius > 1e7 || (topRadius <= 0 && bottomRadius <= 0)) {
      throw new GeoCloudError("Cylinder length and radii must describe a cone or cylinder", "InvalidArgument");
    }
    wire.cylinder = { ...wireSurface(description.cylinder), length, topRadius, bottomRadius };
  }
  if (description.ellipsoid) {
    wire.ellipsoid = { ...wireSurface(description.ellipsoid), radii: wireVec3(description.ellipsoid.radii, "Ellipsoid radii must be positive metres") };
  }
  if (description.model) {
    if (!description.position) throw new GeoCloudError("Model requires a position", "InvalidArgument");
    if (!description.model.resourceId) throw new GeoCloudError("Model requires a session resource", "InvalidArgument");
    wire.model = { resourceId: description.model.resourceId };
  } else if (summary.kind === "Model" && summary.modelDatasetId) {
    wire.model = { resourceId: summary.modelDatasetId };
  }
  if (description.orientation) {
    wire.orientation = {
      heading: description.orientation.heading ?? 0,
      pitch: description.orientation.pitch ?? 0,
      roll: description.orientation.roll ?? 0,
    };
  }
  if (description.scale != null) {
    if (typeof description.scale === "number") wire.scale = { x: description.scale, y: description.scale, z: description.scale };
    else if (description.scale instanceof Cartesian3) wire.scale = { x: description.scale.x, y: description.scale.y, z: description.scale.z };
    else wire.scale = { x: description.scale.x ?? 1, y: description.scale.y ?? 1, z: description.scale.z ?? 1 };
  }
  for (const key of ["kind", "featureId", "partId", "color", "opacity", "pixelSize", "width", "widthUnit", "outline", "outlineColor", "labelText", "positions", "ringCounts", "west", "south", "east", "north", "rotation", "hasExtrusion", "extrudedHeight", "dimensions", "fill"] as const) {
    if (key in description && (description as Record<string, unknown>)[key] !== undefined && wire[key] === undefined) {
      wire[key] = (description as Record<string, unknown>)[key];
    }
  }
  return wire;
}

/** 远端实体代理。几何和属性在服务端，浏览器只保存命令所需的描述。 */
export class Entity {
  readonly id: string;
  name: string;
  show: boolean;
  properties: Record<string, unknown>;
  readonly featureId: string;
  readonly partId: number;
  private wire: Record<string, unknown>;

  private constructor(
    private readonly collection: EntityCollection,
    raw: Record<string, unknown>,
    wire: Record<string, unknown>,
  ) {
    this.id = String(raw.id ?? wire.id ?? "");
    this.name = String(raw.name ?? wire.name ?? "");
    this.show = raw.show !== false && wire.show !== false;
    this.properties = (raw.properties && typeof raw.properties === "object" ? raw.properties : wire.properties ?? {}) as Record<string, unknown>;
    this.featureId = String(raw.featureId ?? "");
    this.partId = Number(raw.partId ?? 0);
    this.wire = { ...wire, ...raw, id: this.id, collectionId: collection.collectionId };
  }

  static fromServer(collection: EntityCollection, raw: Record<string, unknown>, wire?: Record<string, unknown>): Entity {
    return new Entity(collection, raw, wire ?? raw);
  }

  /** @internal 相机定位读取的当前描述，含服务端回写后的坐标。 */
  describeForView(): Record<string, unknown> {
    return this.wire;
  }

  /** @internal */
  payload(patch: EntityDescription = {}): Record<string, unknown> {
    const next: EntityDescription = { ...this.wire, ...patch, id: this.id } as EntityDescription;
    if (patch.properties) next.properties = { ...this.properties, ...patch.properties };
    return entityToWire(next, this.collection.collectionId);
  }

  async setShow(show: boolean): Promise<void> {
    await this.collection.update(this, { show });
  }

  async update(patch: EntityDescription): Promise<void> {
    await this.collection.update(this, patch);
  }

  /** @internal */
  adopt(raw: Record<string, unknown>, wire: Record<string, unknown>): void {
    this.name = String(raw.name ?? wire.name ?? this.name);
    this.show = raw.show !== false && wire.show !== false;
    const props = raw.properties && typeof raw.properties === "object" ? raw.properties : wire.properties;
    this.properties = (props && typeof props === "object" ? props : this.properties) as Record<string, unknown>;
    this.wire = { ...wire, ...raw, id: this.id, collectionId: this.collection.collectionId };
    const kind = raw.kind ?? wire.kind;
    const west = Number(raw.west ?? wire.west);
    if (kind === "Rectangle" && Number.isFinite(west)) {
      const south = Number(raw.south ?? wire.south);
      const east = Number(raw.east ?? wire.east);
      const north = Number(raw.north ?? wire.north);
      const position = (raw.position ?? wire.position) as { height?: number } | undefined;
      this.wire.rectangle = {
        coordinates: new Rectangle(GeoMath.toRadians(west), GeoMath.toRadians(south), GeoMath.toRadians(east), GeoMath.toRadians(north)),
        height: position?.height,
        rotation: Number(raw.rotation ?? wire.rotation ?? 0),
        extrudedHeight: (raw.hasExtrusion ?? wire.hasExtrusion) ? Number(raw.extrudedHeight ?? wire.extrudedHeight) : undefined,
        fill: (raw.fill ?? wire.fill) as boolean | undefined,
        outline: (raw.outline ?? wire.outline) as boolean | undefined,
      };
    }
  }
}

/** 会话内的实体集合。`viewer.entities` 是默认手工集合。 */
export class EntityCollection {
  private readonly items = new Map<string, Entity>();
  private readonly listeners = new Set<CollectionListener>();
  private transport: SessionTransport | null;
  private enqueue: <T>(action: () => Promise<T>) => Promise<T>;
  private _collectionId: string;
  show = true;

  constructor(collectionId: string, transport: SessionTransport | null = null, enqueue?: <T>(action: () => Promise<T>) => Promise<T>) {
    this._collectionId = collectionId;
    this.transport = transport;
    this.enqueue = enqueue ?? ((action) => action());
  }

  get collectionId(): string {
    return this._collectionId;
  }

  get length(): number {
    return this.items.size;
  }

  /** @internal */
  bind(transport: SessionTransport, enqueue: <T>(action: () => Promise<T>) => Promise<T>, collectionId?: string): void {
    this.transport = transport;
    this.enqueue = enqueue;
    if (collectionId) this._collectionId = collectionId;
  }

  getById(id: string): Entity | undefined {
    return this.items.get(id);
  }

  values(): Entity[] {
    return [...this.items.values()];
  }

  collectionChanged = {
    addEventListener: (listener: CollectionListener): (() => void) => {
      this.listeners.add(listener);
      return () => this.listeners.delete(listener);
    },
  };

  private async prepareModel(description: EntityDescription): Promise<EntityDescription> {
    rejectModelAnimation(description.model);
    const model = description.model;
    if (!model || model.resourceId) return description;
    const hasUrl = typeof model.url === "string" && model.url.length > 0;
    const hasPath = typeof model.path === "string" && model.path.length > 0;
    if (hasUrl === hasPath) throw new GeoCloudError("Model requires exactly one of url or path", "InvalidArgument");
    if (!description.position) throw new GeoCloudError("Model requires a position", "InvalidArgument");
    const resource = await this.transport!.createRuntime("model", hasUrl ? { url: model.url } : { path: model.path });
    return { ...description, model: { resourceId: resource.id } };
  }

  async add(description: EntityDescription): Promise<Entity> {
    rejectModelAnimation(description.model);
    const model = description.model;
    const needsResource = !!model && !model.resourceId;
    let entity: Record<string, unknown> | undefined;
    if (needsResource) {
      const hasUrl = typeof model.url === "string" && model.url.length > 0;
      const hasPath = typeof model.path === "string" && model.path.length > 0;
      if (hasUrl === hasPath) throw new GeoCloudError("Model requires exactly one of url or path", "InvalidArgument");
      if (!description.position) throw new GeoCloudError("Model requires a position", "InvalidArgument");
    } else {
      entity = entityToWire(description, this._collectionId);
    }
    return this.enqueue(async () => {
      this.requireTransport();
      if (!entity) {
        const prepared = await this.prepareModel(description);
        entity = entityToWire(prepared, this._collectionId);
      }
      const reply = await this.transport!.requestEntity({ operation: "add", collectionId: this._collectionId, entity });
      const created = Entity.fromServer(this, reply.entity as Record<string, unknown>, entity);
      this.items.set(created.id, created);
      this.emit("added", created);
      return created;
    });
  }

  /** @internal */
  async update(entity: Entity, patch: EntityDescription): Promise<void> {
    const wire = entity.payload(patch);
    await this.enqueue(async () => {
      this.requireTransport();
      const reply = await this.transport!.requestEntity({ operation: "update", collectionId: this._collectionId, entity: wire });
      entity.adopt(reply.entity as Record<string, unknown>, wire);
      this.items.set(entity.id, entity);
      this.emit("changed", entity);
    });
  }

  async remove(entity: Entity): Promise<boolean> {
    return this.removeById(entity.id);
  }

  async removeById(id: string): Promise<boolean> {
    return this.enqueue(async () => {
      this.requireTransport();
      await this.transport!.requestEntity({ operation: "remove", collectionId: this._collectionId, id });
      const existing = this.items.get(id);
      this.items.delete(id);
      if (existing) this.emit("removed", existing);
      return true;
    });
  }

  async removeAll(): Promise<void> {
    await this.enqueue(async () => {
      this.requireTransport();
      await this.transport!.requestEntity({ operation: "removeCollection", collectionId: this._collectionId });
      this.clearLocal();
    });
  }

  async batch(items: Array<{ operation: "add" | "update" | "remove"; id?: string; entity?: EntityDescription }>, atomic = false): Promise<EntityBatchResult> {
    const wireItems = items.map((item) => ({
      operation: item.operation,
      id: item.id,
      entity: item.entity ? entityToWire({ ...item.entity, id: item.id }, this._collectionId) : undefined,
    }));
    return this.enqueue(async () => {
      this.requireTransport();
      const reply = await this.transport!.requestEntity({
        operation: "batch",
        collectionId: this._collectionId,
        atomic,
        items: wireItems,
      });
      const results = Array.isArray(reply.results) ? reply.results as EntityBatchResult["results"] : [];
      results.forEach((result, index) => {
        if (result.ok !== true) return;
        const source = items[index];
        if (!source || source.operation === "remove") {
          const existing = this.items.get(String(result.id ?? source?.id ?? ""));
          if (existing) {
            this.items.delete(existing.id);
            this.emit("removed", existing);
          }
          return;
        }
        if (source.entity && result.id) {
          const entity = Entity.fromServer(this, { id: result.id, properties: source.entity.properties ?? {} }, entityToWire({ ...source.entity, id: result.id }, this._collectionId));
          const event = this.items.has(entity.id) ? "changed" : "added";
          this.items.set(entity.id, entity);
          this.emit(event, entity);
        }
      });
      return { ok: reply.ok === true, partial: reply.partial === true, results };
    });
  }

  async highlight(entity: Entity | null): Promise<void> {
    if (!entity) return;
    await this.enqueue(async () => {
      this.requireTransport();
      await this.transport!.requestEntity({ operation: "highlight", collectionId: this._collectionId, id: entity.id, enabled: true });
    });
  }

  async setShow(visible: boolean): Promise<void> {
    await this.enqueue(async () => {
      this.requireTransport();
      await this.transport!.requestEntity({ operation: "setCollectionVisible", collectionId: this._collectionId, visible });
      this.show = visible;
    });
  }

  /** @internal */
  replaceFromServer(records: Record<string, unknown>[]): void {
    this.clearLocal();
    for (const raw of records) {
      const entity = Entity.fromServer(this, raw);
      if (!entity.id) continue;
      this.items.set(entity.id, entity);
      this.emit("added", entity);
    }
  }

  /** @internal */
  clearLocal(): void {
    for (const entity of this.items.values()) this.emit("removed", entity);
    this.items.clear();
  }

  private requireTransport(): void {
    if (!this.transport) throw new GeoCloudError("Not connected", "NotConnected");
    this.transport.assertOpen();
    this.transport.requireDc();
  }

  private emit(type: "added" | "removed" | "changed", entity: Entity): void {
    for (const listener of this.listeners) listener({ type, entity });
  }
}
