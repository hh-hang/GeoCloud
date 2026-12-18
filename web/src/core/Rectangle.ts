/** 地理矩形，边界为弧度。 */
export class Rectangle {
  constructor(
    public west = 0,
    public south = 0,
    public east = 0,
    public north = 0,
  ) {}

  static fromDegrees(west = 0, south = 0, east = 0, north = 0, result = new Rectangle()): Rectangle {
    const factor = Math.PI / 180;
    result.west = west * factor;
    result.south = south * factor;
    result.east = east * factor;
    result.north = north * factor;
    return result;
  }
}
