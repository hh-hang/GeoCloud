export class GeoCloudError extends Error {
  constructor(
    message: string,
    public readonly code: string,
  ) {
    super(message);
    this.name = "GeoCloudError";
  }
}

export class UnsupportedError extends GeoCloudError {
  constructor(feature: string) {
    super(`Unsupported: ${feature}`, "Unsupported");
    this.name = "UnsupportedError";
  }
}
