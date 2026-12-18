/** 通用大地测量与角度换算工具。 */
export const GeoMath = {
  PI: Math.PI,
  TWO_PI: Math.PI * 2,
  PI_OVER_TWO: Math.PI / 2,
  RADIANS_PER_DEGREE: Math.PI / 180,
  DEGREES_PER_RADIAN: 180 / Math.PI,

  toRadians(degrees: number): number {
    return degrees * GeoMath.RADIANS_PER_DEGREE;
  },

  toDegrees(radians: number): number {
    return radians * GeoMath.DEGREES_PER_RADIAN;
  },

  clamp(value: number, min: number, max: number): number {
    return Math.min(Math.max(value, min), max);
  },

  equalsEpsilon(left: number, right: number, relativeEpsilon = 0, absoluteEpsilon = relativeEpsilon): boolean {
    const diff = Math.abs(left - right);
    return diff <= absoluteEpsilon || diff <= relativeEpsilon * Math.max(Math.abs(left), Math.abs(right));
  },
} as const;
