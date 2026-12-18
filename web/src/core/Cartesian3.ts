import { GeoMath } from "./GeoMath.js";
import { Cartographic } from "./Cartographic.js";
import { geodeticToEcef } from "./wgs84.js";

/** 三维空间直角坐标（WGS84 地心地固坐标 ECEF，单位：米）。 */
export class Cartesian3 {
  static readonly ZERO = Object.freeze(new Cartesian3(0, 0, 0));

  constructor(
    public x = 0,
    public y = 0,
    public z = 0,
  ) {}

  static fromDegrees(longitudeDeg: number, latitudeDeg: number, height = 0, result = new Cartesian3()): Cartesian3 {
    return Cartesian3.fromRadians(GeoMath.toRadians(longitudeDeg), GeoMath.toRadians(latitudeDeg), height, result);
  }

  static fromRadians(longitudeRad: number, latitudeRad: number, height = 0, result = new Cartesian3()): Cartesian3 {
    const p = geodeticToEcef(longitudeRad, latitudeRad, height);
    result.x = p.x;
    result.y = p.y;
    result.z = p.z;
    return result;
  }

  static fromCartographic(cartographic: Cartographic, result = new Cartesian3()): Cartesian3 {
    return Cartesian3.fromRadians(cartographic.longitude, cartographic.latitude, cartographic.height, result);
  }

  static toCartographic(cartesian: Cartesian3, result = new Cartographic()): Cartographic {
    return Cartographic.fromCartesian(cartesian, result);
  }

  static distance(left: Cartesian3, right: Cartesian3): number {
    return Math.hypot(left.x - right.x, left.y - right.y, left.z - right.z);
  }

  static clone(cartesian: Cartesian3, result = new Cartesian3()): Cartesian3 {
    result.x = cartesian.x;
    result.y = cartesian.y;
    result.z = cartesian.z;
    return result;
  }

  static equals(left?: Cartesian3, right?: Cartesian3): boolean {
    return left === right || (!!left && !!right && left.x === right.x && left.y === right.y && left.z === right.z);
  }
}
