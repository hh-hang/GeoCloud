/** 局部目标系下的方位角、俯仰角（弧度）与观察距离（米）。 */
export class HeadingPitchRange {
  constructor(
    public heading = 0,
    public pitch = 0,
    public range = 0,
  ) {}

  static clone(hpr: HeadingPitchRange, result = new HeadingPitchRange()): HeadingPitchRange {
    result.heading = hpr.heading;
    result.pitch = hpr.pitch;
    result.range = hpr.range;
    return result;
  }
}
