import { GeoCloudError } from "../cloud/errors.js";

const UNIX_EPOCH_JULIAN_DAY = 2440587;
const UNIX_EPOCH_SECONDS_OFFSET = 43200; // 1970-01-01T00:00:00Z = JD 2440587.5
const SECONDS_PER_DAY = 86400;

/** 天文儒略日值对象（对齐 CesiumJS `JulianDate`，精度到亚秒级 UTC 时间）。 */
export class JulianDate {
  dayNumber: number;
  secondsOfDay: number;

  constructor(julianDayNumber = 0, secondsOfDay = 0) {
    if (!Number.isFinite(julianDayNumber) || !Number.isFinite(secondsOfDay)) {
      throw new GeoCloudError("JulianDate expects finite dayNumber and secondsOfDay", "InvalidArgument");
    }
    const wholeDays = Math.floor(julianDayNumber);
    const fracSeconds = (julianDayNumber - wholeDays) * SECONDS_PER_DAY + secondsOfDay;
    const extraDays = Math.floor(fracSeconds / SECONDS_PER_DAY);
    this.dayNumber = wholeDays + extraDays;
    this.secondsOfDay = fracSeconds - extraDays * SECONDS_PER_DAY;
  }

  static now(result?: JulianDate): JulianDate {
    return JulianDate.fromDate(new Date(), result);
  }

  static fromDate(date: Date, result?: JulianDate): JulianDate {
    if (!(date instanceof Date) || Number.isNaN(date.getTime())) {
      throw new GeoCloudError("JulianDate.fromDate expects a valid Date", "InvalidArgument");
    }
    return JulianDate.fromUnixSeconds(date.getTime() / 1000, result);
  }

  static fromIso8601(iso8601String: string, result?: JulianDate): JulianDate {
    const parsed = Date.parse(iso8601String);
    if (!Number.isFinite(parsed)) {
      throw new GeoCloudError(`Invalid ISO8601 date string: ${iso8601String}`, "InvalidArgument");
    }
    return JulianDate.fromUnixSeconds(parsed / 1000, result);
  }

  static fromUnixSeconds(unixSeconds: number, result?: JulianDate): JulianDate {
    if (!Number.isFinite(unixSeconds)) {
      throw new GeoCloudError("JulianDate.fromUnixSeconds expects a finite number", "InvalidArgument");
    }
    const totalSeconds = unixSeconds + UNIX_EPOCH_SECONDS_OFFSET;
    const extraDays = Math.floor(totalSeconds / SECONDS_PER_DAY);
    const dayNumber = UNIX_EPOCH_JULIAN_DAY + extraDays;
    const secondsOfDay = totalSeconds - extraDays * SECONDS_PER_DAY;
    if (result) {
      result.dayNumber = dayNumber;
      result.secondsOfDay = secondsOfDay;
      return result;
    }
    return new JulianDate(dayNumber, secondsOfDay);
  }

  static toUnixSeconds(julianDate: JulianDate): number {
    return (julianDate.dayNumber - UNIX_EPOCH_JULIAN_DAY) * SECONDS_PER_DAY
      + julianDate.secondsOfDay - UNIX_EPOCH_SECONDS_OFFSET;
  }

  static toDate(julianDate: JulianDate): Date {
    return new Date(JulianDate.toUnixSeconds(julianDate) * 1000);
  }

  static toIso8601(julianDate: JulianDate): string {
    return JulianDate.toDate(julianDate).toISOString();
  }

  static addSeconds(julianDate: JulianDate, seconds: number, result?: JulianDate): JulianDate {
    if (!Number.isFinite(seconds)) {
      throw new GeoCloudError("JulianDate.addSeconds expects a finite seconds offset", "InvalidArgument");
    }
    const next = new JulianDate(julianDate.dayNumber, julianDate.secondsOfDay + seconds);
    if (result) {
      result.dayNumber = next.dayNumber;
      result.secondsOfDay = next.secondsOfDay;
      return result;
    }
    return next;
  }

  static secondsDifference(left: JulianDate, right: JulianDate): number {
    return (left.dayNumber - right.dayNumber) * SECONDS_PER_DAY + (left.secondsOfDay - right.secondsOfDay);
  }

  static clone(julianDate: JulianDate, result?: JulianDate): JulianDate {
    if (result) {
      result.dayNumber = julianDate.dayNumber;
      result.secondsOfDay = julianDate.secondsOfDay;
      return result;
    }
    return new JulianDate(julianDate.dayNumber, julianDate.secondsOfDay);
  }

  static equals(left: JulianDate, right: JulianDate): boolean {
    return left.dayNumber === right.dayNumber && left.secondsOfDay === right.secondsOfDay;
  }

  clone(result?: JulianDate): JulianDate {
    return JulianDate.clone(this, result);
  }

  toUnixSeconds(): number {
    return JulianDate.toUnixSeconds(this);
  }

  toDate(): Date {
    return JulianDate.toDate(this);
  }

  toIso8601(): string {
    return JulianDate.toIso8601(this);
  }
}
