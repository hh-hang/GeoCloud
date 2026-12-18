/** 局部 ENU 系下的偏航、俯仰、翻滚角（弧度）。 */
export class HeadingPitchRoll {
  constructor(
    public heading = 0,
    public pitch = 0,
    public roll = 0,
  ) {}

  static fromDegrees(headingDeg = 0, pitchDeg = 0, rollDeg = 0, result = new HeadingPitchRoll()): HeadingPitchRoll {
    const factor = Math.PI / 180;
    result.heading = headingDeg * factor;
    result.pitch = pitchDeg * factor;
    result.roll = rollDeg * factor;
    return result;
  }
}
