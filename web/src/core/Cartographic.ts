import { GeoMath } from "./GeoMath.js";
import { ecefToGeodetic } from "./wgs84.js";

/** 大地测量坐标（经纬度采用弧度，高度单位为米）。 */
export class Cartographic {
  static readonly ZERO = Object.freeze(new Cartographic(0, 0, 0));

  constructor(
    public longitude = 0,
    public latitude = 0,
    public height = 0,
  ) {}

  static fromDegrees(longitudeDeg: number, latitudeDeg: number, height = 0, result = new Cartographic()): Cartographic {
    result.longitude = GeoMath.toRadians(longitudeDeg);
    result.latitude = GeoMath.toRadians(latitudeDeg);
    result.height = height;
    return result;
  }

  static fromRadians(longitudeRad: number, latitudeRad: number, height = 0, result = new Cartographic()): Cartographic {
    result.longitude = longitudeRad;
    result.latitude = latitudeRad;
    result.height = height;
    return result;
  }

  static fromCartesian(cartesian: { x: number; y: number; z: number }, result = new Cartographic()): Cartographic {
    const { longitude, latitude, height } = ecefToGeodetic(cartesian.x, cartesian.y, cartesian.z);
    result.longitude = longitude;
    result.latitude = latitude;
    result.height = height;
    return result;
  }

  static clone(cartographic: Cartographic, result = new Cartographic()): Cartographic {
    result.longitude = cartographic.longitude;
    result.latitude = cartographic.latitude;
    result.height = cartographic.height;
    return result;
  }

  static equals(left?: Cartographic, right?: Cartographic): boolean {
    return left === right || (!!left && !!right &&
      left.longitude === right.longitude &&
      left.latitude === right.latitude &&
      left.height === right.height);
  }
}
