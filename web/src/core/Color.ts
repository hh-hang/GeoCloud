/** 归一化 RGBA 颜色值（各通道范围 0..1）。 */
export class Color {
  static readonly WHITE = Object.freeze(new Color(1, 1, 1, 1));
  static readonly BLACK = Object.freeze(new Color(0, 0, 0, 1));
  static readonly RED = Object.freeze(new Color(1, 0, 0, 1));
  static readonly GREEN = Object.freeze(new Color(0, 1, 0, 1));
  static readonly BLUE = Object.freeze(new Color(0, 0, 1, 1));
  static readonly YELLOW = Object.freeze(new Color(1, 1, 0, 1));
  static readonly TRANSPARENT = Object.freeze(new Color(0, 0, 0, 0));

  constructor(
    public red = 1,
    public green = 1,
    public blue = 1,
    public alpha = 1,
  ) {}

  static fromBytes(red = 255, green = 255, blue = 255, alpha = 255): Color {
    return new Color(red / 255, green / 255, blue / 255, alpha / 255);
  }

  static fromCssColorString(color: string): Color {
    const trimmed = color.trim().toLowerCase();
    if (trimmed.startsWith("#")) {
      const hex = trimmed.slice(1);
      if (hex.length === 3 || hex.length === 4) {
        const r = parseInt(hex[0] + hex[0], 16) / 255;
        const g = parseInt(hex[1] + hex[1], 16) / 255;
        const b = parseInt(hex[2] + hex[2], 16) / 255;
        const a = hex.length === 4 ? parseInt(hex[3] + hex[3], 16) / 255 : 1;
        return new Color(r, g, b, a);
      }
      if (hex.length === 6 || hex.length === 8) {
        const r = parseInt(hex.slice(0, 2), 16) / 255;
        const g = parseInt(hex.slice(2, 4), 16) / 255;
        const b = parseInt(hex.slice(4, 6), 16) / 255;
        const a = hex.length === 8 ? parseInt(hex.slice(6, 8), 16) / 255 : 1;
        return new Color(r, g, b, a);
      }
    }
    const named: Record<string, Color> = {
      white: Color.WHITE, black: Color.BLACK, red: Color.RED,
      green: Color.GREEN, blue: Color.BLUE, yellow: Color.YELLOW,
      transparent: Color.TRANSPARENT,
    };
    if (trimmed in named) {
      const c = named[trimmed];
      return new Color(c.red, c.green, c.blue, c.alpha);
    }
    throw new Error(`Unsupported CSS color: ${color}`);
  }

  toCssColorString(): string {
    const r = Math.round(this.red * 255);
    const g = Math.round(this.green * 255);
    const b = Math.round(this.blue * 255);
    return `rgba(${r},${g},${b},${this.alpha})`;
  }
}
