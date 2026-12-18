/** 二维笛卡尔坐标（常用于屏幕像素位置）。 */
export class Cartesian2 {
  static readonly ZERO = Object.freeze(new Cartesian2(0, 0));

  constructor(
    public x = 0,
    public y = 0,
  ) {}

  static clone(cartesian: Cartesian2, result = new Cartesian2()): Cartesian2 {
    result.x = cartesian.x;
    result.y = cartesian.y;
    return result;
  }

  static equals(left?: Cartesian2, right?: Cartesian2): boolean {
    return left === right || (!!left && !!right && left.x === right.x && left.y === right.y);
  }
}
