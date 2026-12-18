import { GeoCloudError, UnsupportedError } from "../cloud/errors.js";
import type { GeoCloudClient } from "../cloud/GeoCloudClient.js";
import type { SessionTransport } from "../cloud/SessionTransport.js";
import { Cartesian2 } from "../core/Cartesian2.js";
import { Cartesian3 } from "../core/Cartesian3.js";
import { Cartographic } from "../core/Cartographic.js";
import type { Clock } from "../core/Clock.js";
import { GeoMath } from "../core/GeoMath.js";
import { Clouds } from "./Clouds.js";
import { Fog } from "./Fog.js";
import { Globe } from "./Globe.js";
import { Moon } from "./Moon.js";
import { PostProcessStages } from "./PostProcessStages.js";
import { PrimitiveCollection } from "./PrimitiveCollection.js";
import { SceneResource } from "./SceneResource.js";
import type { GlobeOptions, GlobeWireOptions } from "./SceneResource.js";
import { SkyAtmosphere } from "./SkyAtmosphere.js";
import { SkyBox } from "./SkyBox.js";
import { Terrain } from "./Terrain.js";
import { ScreenSpaceCameraController } from "../interaction/ScreenSpaceCameraController.js";

export type SavedCamera = {
  lon: number;
  lat: number;
  rangeM: number;
  heightM?: number;
  headingDeg?: number;
  pitchDeg?: number;
};
export type ExampleSelection = {
  activeId: string;
  changed: boolean;
  sceneReplaced?: boolean;
  examples: { id: string; camera?: SavedCamera; clock?: string; layers?: { id: string; kind?: string; runtime?: boolean }[] }[];
};

export interface PickedObject {
  id: string;
  collectionId: string;
  featureId?: string;
  partId?: number;
  name?: string;
  properties?: Record<string, unknown>;
  presentedFrameId?: number;
}

export interface CanvasCoordinates {
  /** 当前视频元素上的像素，原点在左上。对应 `presentedFrameId` 那一帧，而不是之后移动的相机。 */
  position: Cartesian2;
  presentedFrameId: number;
}

export interface PickResult {
  kind: "tileset" | "dem" | "ellipsoid" | "entity" | "none";
  /** 经度（弧度） */
  longitude: number;
  /** 纬度（弧度） */
  latitude: number;
  /** 经度（角度） */
  longitudeDeg: number;
  /** 纬度（角度） */
  latitudeDeg: number;
  /** 高度（米） */
  height: number;
  cartographic: Cartographic;
  cartesian: Cartesian3;
  presentedFrameId: number;
  /** 命中业务对象时填写。坐标字段仍然保留，供只读取经纬度的调用方使用。 */
  object?: PickedObject;
}

export interface SceneHost {
  selectScene(sceneId: string): Promise<ExampleSelection>;
  createRuntimeGlobe(options: GlobeOptions): Promise<SceneResource>;
  getCurrentMode(): string;
  assertOpen(): void;
  enqueue<T>(action: () => Promise<T>): Promise<T>;
}

export type { GlobeWireOptions };

export interface SceneEnvironmentPayload {
  globeShow: boolean;
  skyBoxShow: boolean;
  skyAtmosphereShow: boolean;
  groundAtmosphereShow: boolean;
  enableLighting: boolean;
  shadowsEnabled: boolean;
  moonShow: boolean;
  fogEnabled: boolean;
  fogDensity: number;
  heightFogDensity: number;
  heightFogFalloff: number;
  heightFogBaseHeight: number;
  heightFogMaxOpacity: number;
  atmosphereLightIntensity: number;
  hueShift: number;
  saturationShift: number;
  brightnessShift: number;
  bloomEnabled: boolean;
  bloomIntensity: number;
  lightShaftsEnabled: boolean;
  lightShaftsIntensity: number;
  lensFlareEnabled: boolean;
  lensFlareIntensity: number;
  autoExposureEnabled: boolean;
  exposureBias: number;
  minExposure: number;
  maxExposure: number;
  cloudsShow: boolean;
  cloudCoverage: number;
  cloudDensity: number;
  cloudAltitude: number;
  cloudThickness: number;
  cloudWindSpeed: number;
  cloudShadowStrength: number;
  clockTimeSec?: number;
  clockMultiplier?: number;
  clockShouldAnimate?: boolean;
}

/** 三维场景对象（对齐 CesiumJS `viewer.scene`）。 */
export class Scene {
  readonly globe: Globe;
  readonly primitives: PrimitiveCollection;
  readonly screenSpaceCameraController: ScreenSpaceCameraController;
  readonly postProcessStages: PostProcessStages;
  private _skyBox: SkyBox | undefined;
  private _skyAtmosphere: SkyAtmosphere | undefined;
  private _moon: Moon | undefined;
  private _clouds: Clouds;
  private _fog: Fog;
  private _clock: Clock | undefined;
  private _shadows = false;
  private runtimeTerrainId: string | null = null;

  constructor(
    private readonly transport: SessionTransport,
    private readonly _client: GeoCloudClient,
    private readonly host: SceneHost,
    clock?: Clock,
  ) {
    const sync = () => this.syncEnvironment();
    this._clock = clock;
    this._clock?.bindSync(sync);
    this.globe = new Globe(sync);
    this.primitives = new PrimitiveCollection(this.transport, this.host);
    this.screenSpaceCameraController = new ScreenSpaceCameraController(this.transport);
    this.postProcessStages = new PostProcessStages(sync);
    this._skyBox = new SkyBox({}, sync);
    this._skyAtmosphere = new SkyAtmosphere({}, sync);
    this._moon = new Moon({}, sync);
    this._clouds = new Clouds({}, sync);
    this._fog = new Fog({}, sync);
  }

  get skyBox(): SkyBox | undefined { return this._skyBox; }
  set skyBox(value: SkyBox | undefined) {
    if (value !== undefined && !(value instanceof SkyBox)) {
      throw new GeoCloudError("scene.skyBox expects a SkyBox instance or undefined", "InvalidArgument");
    }
    this._skyBox = value;
    this._skyBox?.bindSync(() => this.syncEnvironment());
    this.syncEnvironment();
  }

  get skyAtmosphere(): SkyAtmosphere | undefined { return this._skyAtmosphere; }
  set skyAtmosphere(value: SkyAtmosphere | undefined) {
    if (value !== undefined && !(value instanceof SkyAtmosphere)) {
      throw new GeoCloudError("scene.skyAtmosphere expects a SkyAtmosphere instance or undefined", "InvalidArgument");
    }
    this._skyAtmosphere = value;
    this._skyAtmosphere?.bindSync(() => this.syncEnvironment());
    this.syncEnvironment();
  }

  get moon(): Moon | undefined { return this._moon; }
  set moon(value: Moon | undefined) {
    if (value !== undefined && !(value instanceof Moon)) {
      throw new GeoCloudError("scene.moon expects a Moon instance or undefined", "InvalidArgument");
    }
    this._moon = value;
    this._moon?.bindSync(() => this.syncEnvironment());
    this.syncEnvironment();
  }

  get clouds(): Clouds { return this._clouds; }
  set clouds(value: Clouds) {
    if (!(value instanceof Clouds)) {
      throw new GeoCloudError("scene.clouds expects a Clouds instance", "InvalidArgument");
    }
    this._clouds = value;
    this._clouds.bindSync(() => this.syncEnvironment());
    this.syncEnvironment();
  }

  get fog(): Fog { return this._fog; }
  set fog(value: Fog) {
    if (!(value instanceof Fog)) {
      throw new GeoCloudError("scene.fog expects a Fog instance", "InvalidArgument");
    }
    this._fog = value;
    this._fog.bindSync(() => this.syncEnvironment());
    this.syncEnvironment();
  }

  /** 是否启用服务端太阳级联软阴影（近地自动激活，高轨自动停用）。 */
  get shadows(): boolean { return this._shadows; }
  set shadows(value: boolean) {
    const next = Boolean(value);
    if (this._shadows === next) return;
    this._shadows = next;
    this.syncEnvironment();
  }

  /** 导出当前天空盒/日月/大气/光照/阴影/高度雾/时钟配置载荷。 */
  toEnvironmentPayload(): SceneEnvironmentPayload {
    const atm = this._skyAtmosphere;
    const payload: SceneEnvironmentPayload = {
      globeShow: this.globe.show,
      skyBoxShow: this._skyBox ? this._skyBox.show : false,
      skyAtmosphereShow: atm ? atm.show : false,
      groundAtmosphereShow: this.globe.showGroundAtmosphere,
      enableLighting: this.globe.enableLighting,
      shadowsEnabled: this._shadows,
      moonShow: this._moon ? this._moon.show : false,
      fogEnabled: this._fog.enabled,
      fogDensity: this._fog.density,
      heightFogDensity: this._fog.heightFogDensity,
      heightFogFalloff: this._fog.heightFogFalloff,
      heightFogBaseHeight: this._fog.heightFogBaseHeight,
      heightFogMaxOpacity: this._fog.heightFogMaxOpacity,
      atmosphereLightIntensity: atm ? atm.atmosphereLightIntensity : 50.0,
      hueShift: atm ? atm.hueShift : 0.0,
      saturationShift: atm ? atm.saturationShift : 0.0,
      brightnessShift: atm ? atm.brightnessShift : 0.0,
      bloomEnabled: this.postProcessStages.bloom.enabled,
      bloomIntensity: this.postProcessStages.bloom.intensity,
      lightShaftsEnabled: this.postProcessStages.lightShafts.enabled,
      lightShaftsIntensity: this.postProcessStages.lightShafts.intensity,
      lensFlareEnabled: this.postProcessStages.lensFlare.enabled,
      lensFlareIntensity: this.postProcessStages.lensFlare.intensity,
      autoExposureEnabled: this.postProcessStages.autoExposure.enabled,
      exposureBias: this.postProcessStages.autoExposure.exposureBias,
      minExposure: this.postProcessStages.autoExposure.minExposure,
      maxExposure: this.postProcessStages.autoExposure.maxExposure,
      cloudsShow: this._clouds.show,
      cloudCoverage: this._clouds.coverage,
      cloudDensity: this._clouds.density,
      cloudAltitude: this._clouds.altitude,
      cloudThickness: this._clouds.thickness,
      cloudWindSpeed: this._clouds.windSpeed,
      cloudShadowStrength: this._clouds.shadowStrength,
    };
    if (this._clock) {
      payload.clockTimeSec = this._clock.currentTime.toUnixSeconds();
      payload.clockMultiplier = this._clock.multiplier;
      payload.clockShouldAnimate = this._clock.shouldAnimate;
    }
    return payload;
  }

  /** @internal */
  syncEnvironment(): void {
    if (!this.transport.hasOpenDc) return;
    void this.transport.requestLayerChange({
      operation: "setEnvironment",
      ...this.toEnvironmentPayload(),
    }).catch(() => undefined);
  }

  /** 返回当前视频画面关联元素，用于 `new ScreenSpaceEventHandler(viewer.scene.canvas)`。 */
  get canvas(): HTMLElement | null {
    return this.transport.canvas;
  }

  /** 切换至服务端已保存场景（GeoCloud 场景目录能力）。 */
  select(sceneId: string): Promise<ExampleSelection> {
    return this.host.enqueue(() => this.host.selectScene(sceneId));
  }

  /** 在当前独立会话创建临时地球（`globe: false` 后按需启用）。 */
  createGlobe(options: GlobeOptions = {}): Promise<SceneResource> {
    return this.host.enqueue(() => this.host.createRuntimeGlobe(options));
  }

  /** 清空当前场景到空白画面。 */
  clear(): Promise<ExampleSelection> {
    return this.select("empty");
  }

  async setTerrain(terrainOrPromise: Terrain | Promise<Terrain>): Promise<void> {
    const resolved = await terrainOrPromise;
    if (!(resolved instanceof Terrain)) {
      throw new GeoCloudError("scene.setTerrain expects a Terrain instance", "InvalidArgument");
    }
    return this.host.enqueue(async () => {
      this.host.assertOpen();
      this.transport.requireDc();
      if (this.host.getCurrentMode() !== "globe") {
        throw new UnsupportedError("scene.setTerrain requires an active globe");
      }
      const source = resolved.toGlobeSource();
      const previousId = this.runtimeTerrainId;
      let nextId: string | null = null;
      try {
        if (!source) {
          await this.transport.requestLayerChange({ operation: "setTerrain", assetId: 0 });
        } else if (typeof source.url === "string") {
          const absUrl = this.transport.absoluteAssetUrl(source.url);
          const resource = await this.transport.createRuntime("terrain", { url: absUrl });
          nextId = resource.id;
          await this.transport.requestLayerChange({ operation: "setTerrain", layerId: resource.id });
        } else {
          await this.transport.requestLayerChange({ operation: "setTerrain", assetId: source.assetId });
        }
        this.runtimeTerrainId = nextId;
        if (previousId) await this.transport.releaseRuntime(previousId).catch(() => undefined);
      } catch (error) {
        if (nextId) await this.transport.releaseRuntime(nextId).catch(() => undefined);
        throw error;
      }
    });
  }

  /** @internal */
  async disposeRuntimeTerrain(): Promise<void> {
    const id = this.runtimeTerrainId;
    this.runtimeTerrainId = null;
    if (id) await this.transport.releaseRuntime(id).catch(() => undefined);
  }

  /** @internal */
  retireRuntimeTerrain(): void {
    this.runtimeTerrainId = null;
  }

  /**
   * 把世界坐标投到当前视频元素的像素上。
   * 省略帧号时使用最近一次已呈现画面；未知帧或点在该帧相机后方时失败，不会改用更新的相机。
   */
  async cartesianToCanvasCoordinates(position: Cartesian3, presentedFrameId?: number): Promise<CanvasCoordinates> {
    if (!(position instanceof Cartesian3) || ![position.x, position.y, position.z].every(Number.isFinite)) {
      throw new GeoCloudError("cartesianToCanvasCoordinates requires a finite Cartesian3", "InvalidArgument");
    }
    this.host.assertOpen();
    this.transport.requireDc();
    const frameId = presentedFrameId ?? this.transport.getPresentedFrameId();
    if (frameId == null || !Number.isFinite(frameId)) {
      throw new GeoCloudError("no presentedFrameId yet", "Unavailable");
    }
    const el = this.canvas;
    if (!el) {
      throw new GeoCloudError("cartesianToCanvasCoordinates requires a DOM video surface", "Unavailable");
    }
    const rect = el.getBoundingClientRect();
    if (!(rect.width > 0 && rect.height > 0)) {
      throw new GeoCloudError("Video surface has zero size", "Unavailable");
    }
    const raw = await this.transport.requestControl<Record<string, unknown>>("geo-camera", {
      operation: "worldToWindow",
      presentedFrameId: frameId,
      ecef: [position.x, position.y, position.z],
    }, 5000);
    const x = Number(raw.x);
    const y = Number(raw.y);
    const width = Number(raw.width);
    const height = Number(raw.height);
    const frame = Number(raw.presentedFrameId);
    if (![x, y, width, height, frame].every(Number.isFinite) || width <= 0 || height <= 0) {
      throw new GeoCloudError("world-to-window result is incomplete", "Unavailable");
    }
    return {
      position: new Cartesian2(x / width * rect.width, y / height * rect.height),
      presentedFrameId: frame,
    };
  }

  /** 对齐 CesiumJS `scene.pick(windowPosition)`：输入像素坐标，异步返回拾取结果或 `undefined`。 */
  async pick(windowPosition: Cartesian2): Promise<PickResult | undefined> {
    if (!(windowPosition instanceof Cartesian2) &&
        (!windowPosition || !Number.isFinite((windowPosition as { x?: number }).x) ||
         !Number.isFinite((windowPosition as { y?: number }).y))) {
      throw new GeoCloudError("scene.pick requires a Cartesian2 window position", "InvalidArgument");
    }
    this.host.assertOpen();
    this.transport.requireDc();
    const el = this.canvas;
    if (!el) {
      throw new GeoCloudError("scene.pick requires a DOM video surface; use normalized pick when headless", "Unavailable");
    }
    const rect = el.getBoundingClientRect();
    const width = rect.width;
    const height = rect.height;
    if (!(width > 0 && height > 0)) {
      throw new GeoCloudError("Video surface has zero size", "Unavailable");
    }
    const nx = GeoMath.clamp(windowPosition.x / width, 0, 1);
    const ny = GeoMath.clamp(windowPosition.y / height, 0, 1);
    const raw = await this.transport.requestPick(nx, ny);
    if (raw.ok !== true) return undefined;
    const lonDeg = Number(raw.lon);
    const latDeg = Number(raw.lat);
    const heightM = Number(raw.heightM ?? 0);
    const ecef = Array.isArray(raw.ecef) ? raw.ecef.map(Number) : null;
    const cartesian = ecef && ecef.length === 3 && ecef.every(Number.isFinite)
      ? new Cartesian3(ecef[0], ecef[1], ecef[2])
      : Cartesian3.fromDegrees(lonDeg, latDeg, heightM);
    const cartographic = Cartographic.fromDegrees(lonDeg, latDeg, heightM);
    const rawKind = String(raw.kind ?? "none");
    const kind: PickResult["kind"] =
      rawKind === "tileset" || rawKind === "dem" || rawKind === "ellipsoid" || rawKind === "entity" ? rawKind : "none";
    const rawObject = raw.object;
    const object = rawObject && typeof rawObject === "object"
      ? rawObject as PickedObject
      : undefined;
    return {
      kind,
      longitude: cartographic.longitude,
      latitude: cartographic.latitude,
      longitudeDeg: lonDeg,
      latitudeDeg: latDeg,
      height: heightM,
      cartographic,
      cartesian,
      presentedFrameId: Number(raw.presentedFrameId ?? object?.presentedFrameId ?? 0),
      object,
    };
  }
}
