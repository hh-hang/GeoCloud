import { GeoMath } from "./GeoMath.js";

// WGS84 椭球参数，与服务端 src/geo/ellipsoid.h 保持一致。
const WGS84_A = 6378137.0;
const WGS84_F = 1.0 / 298.257223563;
const WGS84_E2 = WGS84_F * (2.0 - WGS84_F);
const WGS84_B = WGS84_A * (1.0 - WGS84_F);

/** 将弧度经纬高（WGS84）转为 ECEF 空间直角坐标（米）。 */
export function geodeticToEcef(lonRad: number, latRad: number, heightM: number): { x: number; y: number; z: number } {
  const sL = Math.sin(latRad);
  const cL = Math.cos(latRad);
  const sO = Math.sin(lonRad);
  const cO = Math.cos(lonRad);
  const n = WGS84_A / Math.sqrt(1.0 - WGS84_E2 * sL * sL);
  return {
    x: (n + heightM) * cL * cO,
    y: (n + heightM) * cL * sO,
    z: (n * (1.0 - WGS84_E2) + heightM) * sL,
  };
}

/** 将 ECEF 空间直角坐标（米）迭代转为弧度经纬高（WGS84）。 */
export function ecefToGeodetic(x: number, y: number, z: number): { longitude: number; latitude: number; height: number } {
  const longitude = Math.atan2(y, x);
  const pXY = Math.hypot(x, y);
  if (pXY < 1e-12) {
    return {
      longitude,
      latitude: z >= 0 ? GeoMath.PI_OVER_TWO : -GeoMath.PI_OVER_TWO,
      height: Math.abs(z) - WGS84_B,
    };
  }
  let latitude = Math.atan2(z, pXY * (1.0 - WGS84_E2));
  for (let i = 0; i < 8; i++) {
    const sL = Math.sin(latitude);
    const n = WGS84_A / Math.sqrt(1.0 - WGS84_E2 * sL * sL);
    const h = pXY / Math.cos(latitude) - n;
    const next = Math.atan2(z, pXY * (1.0 - WGS84_E2 * n / (n + h)));
    if (Math.abs(next - latitude) < 1e-12) {
      latitude = next;
      break;
    }
    latitude = next;
  }
  const sL = Math.sin(latitude);
  const n = WGS84_A / Math.sqrt(1.0 - WGS84_E2 * sL * sL);
  const height = pXY / Math.cos(latitude) - n;
  return { longitude, latitude, height };
}
