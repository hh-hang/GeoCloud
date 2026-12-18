import { Cartesian3 } from "../core/Cartesian3.js";
import { GeoMath } from "../core/GeoMath.js";
import { Rectangle } from "../core/Rectangle.js";
import { Entity } from "../datasource/EntityCollection.js";

export interface ViewSphere {
  center: Cartesian3;
  radius: number;
}

function record(value: unknown): Record<string, unknown> | null {
  return value && typeof value === "object" ? value as Record<string, unknown> : null;
}

function finite(value: unknown): number | null {
  const number = Number(value);
  return Number.isFinite(number) ? number : null;
}

function lonLat(value: unknown): { lon: number; lat: number; height: number } | null {
  const item = record(value);
  if (!item) return null;
  const lon = finite(item.lon);
  const lat = finite(item.lat);
  const height = finite(item.height ?? item.heightM ?? 0);
  if (lon == null || lat == null || height == null) return null;
  if (Math.abs(lon) > 180 || Math.abs(lat) > 90) return null;
  return { lon, lat, height };
}

function scaleOf(value: unknown): { x: number; y: number; z: number } {
  if (typeof value === "number" && Number.isFinite(value) && value > 0) return { x: value, y: value, z: value };
  const item = record(value);
  const axis = (key: string) => {
    const number = finite(item?.[key]);
    return number != null && number > 0 ? number : 1;
  };
  return { x: axis("x"), y: axis("y"), z: axis("z") };
}

function vec3(value: unknown): { x: number; y: number; z: number } | null {
  if (value instanceof Cartesian3) return { x: value.x, y: value.y, z: value.z };
  const item = record(value);
  if (!item) return null;
  const x = finite(item.x);
  const y = finite(item.y);
  const z = finite(item.z);
  if (x == null || y == null || z == null) return null;
  return { x, y, z };
}

function pushPoint(samples: Cartesian3[], value: unknown): void {
  const point = lonLat(value);
  if (point) samples.push(Cartesian3.fromDegrees(point.lon, point.lat, point.height));
}

function rectangleDegrees(wire: Record<string, unknown>): { west: number; south: number; east: number; north: number } | null {
  const graphic = record(wire.rectangle);
  const coordinates = graphic?.coordinates;
  if (coordinates instanceof Rectangle) {
    return {
      west: GeoMath.toDegrees(coordinates.west),
      south: GeoMath.toDegrees(coordinates.south),
      east: GeoMath.toDegrees(coordinates.east),
      north: GeoMath.toDegrees(coordinates.north),
    };
  }
  const box = record(coordinates);
  const source = box ?? (wire.kind === "Rectangle" ? wire : null);
  if (!source) return null;
  const west = finite(source.west);
  const south = finite(source.south);
  const east = finite(source.east);
  const north = finite(source.north);
  if (west == null || south == null || east == null || north == null) return null;
  return { west, south, east, north };
}

function localRadius(wire: Record<string, unknown>): number {
  const scale = scaleOf(wire.scale);
  const box = record(wire.box);
  const boxSize = vec3(box?.dimensions) ?? (wire.kind === "Box" ? vec3(wire.dimensions) : null);
  if (boxSize && boxSize.x > 0 && boxSize.y > 0 && boxSize.z > 0) {
    return 0.5 * Math.hypot(boxSize.x * scale.x, boxSize.y * scale.y, boxSize.z * scale.z);
  }
  const cylinder = record(wire.cylinder);
  const cylinderDims = wire.kind === "Cylinder" ? vec3(wire.dimensions) : null;
  const length = finite(cylinder?.length) ?? cylinderDims?.x ?? null;
  const bottom = finite(cylinder?.bottomRadius) ?? cylinderDims?.y ?? null;
  const top = finite(cylinder?.topRadius) ?? cylinderDims?.z ?? null;
  if (length != null && length > 0 && bottom != null && top != null && bottom >= 0 && top >= 0) {
    return 0.5 * Math.hypot(length * scale.z, 2 * Math.max(bottom * scale.y, top * scale.x));
  }
  const ellipsoid = record(wire.ellipsoid);
  const radii = vec3(ellipsoid?.radii) ?? (wire.kind === "Ellipsoid" ? vec3(wire.dimensions) : null);
  if (radii && radii.x > 0 && radii.y > 0 && radii.z > 0) {
    return Math.max(radii.x * scale.x, radii.y * scale.y, radii.z * scale.z);
  }
  const ellipse = record(wire.ellipse);
  const major = finite(ellipse?.semiMajorAxis) ?? (wire.kind === "Ellipse" ? vec3(wire.dimensions)?.x ?? null : null);
  const minor = finite(ellipse?.semiMinorAxis) ?? (wire.kind === "Ellipse" ? vec3(wire.dimensions)?.y ?? null : null);
  if (major != null && minor != null && major > 0 && minor > 0) {
    return Math.max(major, minor) * Math.max(scale.x, scale.y);
  }
  const circle = finite(record(wire.circle)?.radius);
  if (circle != null && circle > 0) return circle * Math.max(scale.x, scale.y);
  if (wire.model || wire.kind === "Model") return Math.max(20, 25 * Math.max(scale.x, scale.y, scale.z));
  return 20;
}

export function entityViewSphere(entity: Entity): ViewSphere | null {
  const wire = entity.describeForView();
  const samples: Cartesian3[] = [];
  const listed = Array.isArray(wire.positions) ? wire.positions : [];
  for (const item of listed) pushPoint(samples, item);
  const polyline = record(wire.polyline);
  if (Array.isArray(polyline?.positions)) for (const item of polyline.positions) pushPoint(samples, item);
  const polygon = record(record(wire.polygon)?.hierarchy);
  if (Array.isArray(polygon?.positions)) for (const item of polygon.positions) pushPoint(samples, item);
  const bounds = rectangleDegrees(wire);
  if (bounds) {
    const height = lonLat(wire.position)?.height ?? finite(record(wire.rectangle)?.height) ?? 0;
    for (const lon of [bounds.west, bounds.east]) {
      for (const lat of [bounds.south, bounds.north]) samples.push(Cartesian3.fromDegrees(lon, lat, height));
    }
  }
  if (samples.length === 0) pushPoint(samples, wire.position);
  if (samples.length === 0) return null;

  const center = new Cartesian3(0, 0, 0);
  for (const sample of samples) {
    center.x += sample.x;
    center.y += sample.y;
    center.z += sample.z;
  }
  center.x /= samples.length;
  center.y /= samples.length;
  center.z /= samples.length;
  let radius = samples.length === 1 ? localRadius(wire) : 0;
  for (const sample of samples) radius = Math.max(radius, Cartesian3.distance(center, sample));
  return { center, radius: Math.max(radius, 1) };
}

export function entitiesViewSphere(entities: readonly Entity[]): ViewSphere | null {
  const spheres = entities.map(entityViewSphere).filter((item): item is ViewSphere => item != null);
  if (spheres.length === 0) return null;
  const center = new Cartesian3(0, 0, 0);
  for (const sphere of spheres) {
    center.x += sphere.center.x;
    center.y += sphere.center.y;
    center.z += sphere.center.z;
  }
  center.x /= spheres.length;
  center.y /= spheres.length;
  center.z /= spheres.length;
  let radius = 0;
  for (const sphere of spheres) {
    radius = Math.max(radius, Cartesian3.distance(center, sphere.center) + sphere.radius);
  }
  return { center, radius: Math.max(radius, 1) };
}
