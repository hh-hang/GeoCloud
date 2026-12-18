import { GeoCloudClient } from "./cloud/GeoCloudClient.js";
import { GeoCloudError, UnsupportedError } from "./cloud/errors.js";
import type { GeoCloudEventMap, GeoCloudEventName } from "./cloud/events.js";
import { SessionTransport } from "./cloud/SessionTransport.js";
import type { LeaseCamera, SceneResult, ViewerSession } from "./cloud/SessionTransport.js";
import { CustomDataSource } from "./datasource/CustomDataSource.js";
import { DataSourceCollection } from "./datasource/DataSourceCollection.js";
import { Entity, EntityCollection } from "./datasource/EntityCollection.js";
import { GeoJsonDataSource } from "./datasource/GeoJsonDataSource.js";
import { Clock, DEFAULT_CLOCK_ISO8601 } from "./core/Clock.js";
import { GeoMath } from "./core/GeoMath.js";
import { JulianDate } from "./core/JulianDate.js";
import type { HeadingPitchRange } from "./core/HeadingPitchRange.js";
import { Camera } from "./interaction/Camera.js";
import { entitiesViewSphere } from "./interaction/viewTarget.js";
import { ImageryLayer } from "./scene/ImageryLayer.js";
import { ImageryLayerCollection } from "./scene/ImageryLayerCollection.js";
import { Scene } from "./scene/Scene.js";
import type { ExampleSelection } from "./scene/Scene.js";
import { SceneResource } from "./scene/SceneResource.js";
import type { BaseLayerOption, GlobeOptions, GlobeSource, GlobeWireOptions, TerrainOption } from "./scene/SceneResource.js";
import { Terrain } from "./scene/Terrain.js";
import { Tileset3D } from "./scene/Tileset3D.js";

export type { BaseLayerOption, TerrainOption };
export interface ViewerFlyToOptions {
  offset?: HeadingPitchRange;
  duration?: number;
}

export type ViewerViewTarget =
  | Tileset3D
  | Entity
  | Entity[]
  | EntityCollection
  | GeoJsonDataSource
  | CustomDataSource;

export type ViewerOptions = {
  /** GeoCloud HTTP 服务根地址，默认使用页面同域。 */
  httpBase?: string;
  /** 直连 WebSocket 信令端口。 */
  wsPort?: number;
  /** 显式 WebSocket / WSS 信令地址（用于反向代理场景）。 */
  wsUrl?: string;
  token?: string;
  sessionId?: string;
  /** STUN / TURN 服务器配置。 */
  iceServers?: RTCIceServer[];
  videoElement?: HTMLVideoElement | null;
  /** 默认创建地球；false 保留空白画面（已保存 initialScene 优先）。 */
  globe?: boolean;
  /** 初始底图图层（仅接受 `ImageryLayer` 实例、Promise 或 `false`）。 */
  baseLayer?: BaseLayerOption;
  /** 初始地形（仅接受 `Terrain` 实例或 Promise）。 */
  terrain?: TerrainOption;
  /** 优先加载的已保存场景 ID。 */
  initialScene?: string;
  /** 是否开启服务端太阳级联软阴影（对齐 CesiumJS `shadows`，默认 `false`）。 */
  shadows?: boolean;
};

/** GeoCloud 浏览器核心门面类（接口风格对齐 CesiumJS，渲染与数据计算在远端 GPU 执行）。 */
export class Viewer {
  readonly scene: Scene;
  readonly camera: Camera;
  readonly clock: Clock;
  readonly imageryLayers: ImageryLayerCollection;
  readonly dataSources: DataSourceCollection;
  readonly entities: EntityCollection;

  private readonly client: GeoCloudClient;
  private readonly transport: SessionTransport;
  private startTask: Promise<void> | null = null;
  private sceneChanges: Promise<void> = Promise.resolve();
  private activeRuntimeScene: SceneResource | null = null;
  private currentMode = "empty";
  private readyResolve!: (viewer: Viewer) => void;
  private readyReject!: (reason?: unknown) => void;
  readonly readyPromise: Promise<Viewer>;

  constructor(
    private readonly container: HTMLElement | string | null,
    private readonly opts: ViewerOptions = {},
  ) {
    this.client = new GeoCloudClient({ httpBase: opts.httpBase });
    this.transport = new SessionTransport({
      container: this.container,
      client: this.client,
      wsPort: opts.wsPort,
      wsUrl: opts.wsUrl,
      token: opts.token,
      sessionId: opts.sessionId,
      iceServers: opts.iceServers,
      videoElement: opts.videoElement,
      initialScene: opts.initialScene,
      hasExplicitGlobeOptions: [opts.globe, opts.baseLayer, opts.terrain].some((v) => v !== undefined),
      onCameraPose: (camera) => this.camera.syncTelemetry(camera),
    });

    const enqueue = <T>(action: () => Promise<T>): Promise<T> => this.enqueue(action);
    this.camera = new Camera(this.transport);
    this.clock = new Clock();
    this.imageryLayers = new ImageryLayerCollection(this.transport, enqueue);
    this.dataSources = new DataSourceCollection(this.transport, enqueue);
    this.entities = new EntityCollection("viewer", this.transport, enqueue);
    this.scene = new Scene(this.transport, this.client, {
      selectScene: (sceneId) => this.selectScene(sceneId),
      createRuntimeGlobe: async (options) => this.loadRuntimeScene("globe", await this.resolveGlobeOptions(options)),
      getCurrentMode: () => this.currentMode,
      assertOpen: () => this.transport.assertOpen(),
      enqueue,
    }, this.clock);
    if (opts.shadows !== undefined) {
      this.scene.shadows = Boolean(opts.shadows);
    }

    this.readyPromise = new Promise<Viewer>((resolve, reject) => {
      this.readyResolve = resolve;
      this.readyReject = reject;
    });
    this.readyPromise.catch(() => undefined);
  }

  get session(): ViewerSession | null {
    return this.transport.session;
  }

  /** 对齐 CesiumJS `viewer.shadows`：控制服务端地形/3D 建筑太阳级联软阴影开关。 */
  get shadows(): boolean {
    return this.scene.shadows;
  }

  set shadows(value: boolean) {
    this.scene.shadows = Boolean(value);
  }

  on<K extends GeoCloudEventName>(event: K, fn: (payload: GeoCloudEventMap[K]) => void): void {
    this.transport.on(event, fn);
  }

  off<K extends GeoCloudEventName>(event: K, fn: (payload: GeoCloudEventMap[K]) => void): void {
    this.transport.off(event, fn);
  }

  /** 申请托管渲染会话并建立视频连接。 */
  init(): Promise<void> {
    return this.start(true);
  }

  /** 使用显式信令地址与口令直连已有渲染会话。 */
  connect(): Promise<void> {
    return this.start(false);
  }

  async destroy(): Promise<void> {
    if (this.transport.isClosed) return;
    this.scene.screenSpaceCameraController.detach();
    await this.transport.destroy();
    await this.startTask?.catch(() => undefined);
    this.retireAllResources();
    this.readyReject(new GeoCloudError("viewer destroyed", "InvalidState"));
    this.transport.emit("disconnected", { reason: "destroy" });
  }

  /**
   * 飞到实体、实体集合、数据源或 3D Tiles 包围球。
   * `true` 表示飞到并结束，`false` 表示飞行被取消。`duration` 省略或为 0 时立即到位。
   */
  async flyTo(target: ViewerViewTarget, options: ViewerFlyToOptions = {}): Promise<boolean> {
    const pose = await this.viewPose(target, options);
    return this.camera.flyToTarget(pose.center, pose.range, {
      heading: options.offset?.heading,
      pitch: options.offset?.pitch ?? -0.6,
      duration: options.duration,
    });
  }

  /** 与 `flyTo` 相同的目标，立即切换视角。 */
  zoomTo(target: ViewerViewTarget, options: { offset?: HeadingPitchRange } = {}): Promise<boolean> {
    return this.flyTo(target, { offset: options.offset, duration: 0 });
  }

  private async viewPose(target: ViewerViewTarget, options: ViewerFlyToOptions): Promise<{ center: { x: number; y: number; z: number }; range: number }> {
    if (target instanceof Tileset3D) {
      await target.readyPromise;
      if (target.isDestroyed()) throw new GeoCloudError("Tileset has been destroyed", "InvalidState");
      const bounds = target.boundingSphere;
      if (!bounds) throw new GeoCloudError("Tileset has no boundingSphere metadata", "Unavailable");
      const range = options.offset && Number.isFinite(options.offset.range) && options.offset.range > 0
        ? options.offset.range
        : Math.max(200, bounds.radius * 2.5);
      return { center: bounds.center, range };
    }
    const entities = target instanceof Entity
      ? [target]
      : Array.isArray(target)
        ? target
        : target instanceof EntityCollection
          ? target.values()
          : target instanceof GeoJsonDataSource || target instanceof CustomDataSource
            ? target.entities.values()
            : null;
    if (!entities || entities.some((item) => !(item instanceof Entity))) {
      throw new UnsupportedError("viewer.flyTo supports an entity, entity collection, data source, or Tileset3D");
    }
    const sphere = entitiesViewSphere(entities);
    if (!sphere) throw new GeoCloudError("Target has no viewable geometry", "Unavailable");
    const range = options.offset && Number.isFinite(options.offset.range) && options.offset.range > 0
      ? options.offset.range
      : Math.max(200, sphere.radius * 2.5);
    return { center: sphere.center, range };
  }

  getPresentedFrameId(): number | null {
    return this.transport.getPresentedFrameId();
  }

  getStats(): Promise<RTCStatsReport> | undefined {
    return this.transport.getStats();
  }

  private start(managed: boolean): Promise<void> {
    if (this.transport.isClosed) {
      return Promise.reject(new GeoCloudError("viewer destroyed", "InvalidState"));
    }
    if (this.startTask) return this.startTask;
    if (this.transport.isConnected) return Promise.resolve();
    this.startTask = this.openSession(managed).then(() => {
      this.readyResolve(this);
    }).catch(async (error) => {
      this.scene.screenSpaceCameraController.detach();
      await this.transport.failAndCleanup();
      this.retireAllResources();
      this.readyReject(error);
      throw error;
    }).finally(() => {
      this.startTask = null;
    });
    return this.startTask;
  }

  private async openSession(managed: boolean): Promise<void> {
    const info = await this.transport.open(managed);
    if (info.sceneSharing === "independent" && info.sceneId) {
      const result = await this.applyScene(info.sceneId);
      info.sceneMode = result.sceneMode;
    }
    this.currentMode = info.sceneMode;
    if (info.runtimeDefault && this.opts.globe !== false) {
      await this.loadRuntimeScene("globe", await this.resolveGlobeOptions());
    }
    if (info.camera && !info.runtimeDefault) {
      this.sendSceneCamera(info.camera);
    }
    this.transport.assertOpen();
    this.transport.requireDc();
    this.mountControls();
    if (info.clock && !info.runtimeDefault) {
      this.applySceneClock(info.clock);
    }
    this.scene.syncEnvironment();
    this.transport.emit("connected", { sessionId: this.transport.session!.sessionId });
  }

  private sendSceneCamera(camera: LeaseCamera): void {
    const payload: Record<string, unknown> = {
      type: "geo-camera",
      operation: camera.headingDeg !== undefined || camera.pitchDeg !== undefined ? "lookAt" : "flyTo",
      lon: camera.lon,
      lat: camera.lat,
      heightM: camera.heightM ?? 0,
      rangeM: camera.rangeM,
    };
    if (typeof camera.headingDeg === "number" && Number.isFinite(camera.headingDeg)) {
      payload.heading = GeoMath.toRadians(camera.headingDeg);
    }
    if (typeof camera.pitchDeg === "number" && Number.isFinite(camera.pitchDeg)) {
      payload.pitch = GeoMath.toRadians(camera.pitchDeg);
    }
    this.transport.sendGeo(payload);
  }

  private applySceneClock(clockIso?: string): void {
    this.clock.shouldAnimate = false;
    this.clock.currentTime = JulianDate.fromIso8601(clockIso ?? DEFAULT_CLOCK_ISO8601);
  }

  private mountControls(): void {
    this.scene.screenSpaceCameraController.attach(this.transport.canvas);
  }

  private applyScene(exampleId: string): Promise<SceneResult> {
    return this.transport.requestControl<SceneResult>("geo-scene", { exampleId }, 30000);
  }

  private async selectScene(exampleId: string): Promise<ExampleSelection> {
    this.transport.assertOpen();
    this.transport.requireDc();
    const session = this.transport.session;
    if (session?.sceneSharing !== "independent") {
      return this.transport.post("/api/examples/run", {
        exampleId,
        ...this.transport.credentials(),
      });
    }
    const entry = await this.client.scenes.get(exampleId);
    if (this.transport.session?.sessionId !== session.sessionId) {
      throw new GeoCloudError("渲染服务已断开", "NotConnected");
    }
    const result = await this.applyScene(exampleId);
    if (this.transport.session?.sessionId !== session.sessionId) {
      throw new GeoCloudError("渲染服务已断开", "NotConnected");
    }
    this.transport.updateConnectionScene(result.sceneId);
    this.currentMode = result.sceneMode;
    if (result.changed) {
      await this.disposeAllRuntimeResources();
      this.transport.clearPresentedFrameId();
      this.mountControls();
      this.applySceneClock(entry.clock);
      this.scene.syncEnvironment();
      if (entry.camera) {
        this.sendSceneCamera(entry.camera);
      }
    }
    return {
      activeId: result.sceneId,
      changed: false,
      sceneReplaced: result.changed === true,
      examples: [entry],
    };
  }

  private enqueue<T>(action: () => Promise<T>): Promise<T> {
    const task = this.sceneChanges.then(() => {
      this.transport.assertOpen();
      return action();
    });
    this.sceneChanges = task.then(() => undefined, () => undefined);
    return task;
  }

  private async resolveGlobeOptions(options: GlobeOptions = {}): Promise<GlobeWireOptions> {
    if (!options || typeof options !== "object" ||
        Object.keys(options).some((key) => key !== "baseLayer" && key !== "terrain")) {
      throw new GeoCloudError("Globe options support baseLayer and terrain", "InvalidArgument");
    }
    const rawBase = await (options.baseLayer !== undefined ? options.baseLayer : this.opts.baseLayer);
    const rawTerrain = await (options.terrain !== undefined ? options.terrain : this.opts.terrain);

    let baseLayer: boolean | GlobeSource = false;
    if (rawBase !== undefined && rawBase !== false) {
      if (!(rawBase instanceof ImageryLayer)) {
        throw new GeoCloudError("baseLayer must be an ImageryLayer instance or false", "InvalidArgument");
      }
      const src = rawBase.toGlobeSource();
      baseLayer = src
        ? (typeof src.url === "string"
            ? { url: this.transport.absoluteAssetUrl(src.url), credit: src.credit }
            : { assetId: src.assetId, credit: src.credit })
        : false;
    }

    let terrain: boolean | GlobeSource = false;
    if (rawTerrain !== undefined) {
      if (!(rawTerrain instanceof Terrain)) {
        throw new GeoCloudError("terrain must be a Terrain instance", "InvalidArgument");
      }
      const src = rawTerrain.toGlobeSource();
      terrain = src
        ? (typeof src.url === "string"
            ? { url: this.transport.absoluteAssetUrl(src.url), credit: src.credit }
            : { assetId: src.assetId, credit: src.credit })
        : false;
    }

    return { baseLayer, terrain };
  }

  private retireAllResources(): void {
    this.activeRuntimeScene?.retire();
    this.activeRuntimeScene = null;
    this.camera.resetTelemetry();
    this.scene.retireRuntimeTerrain();
    this.scene.primitives.retireAll();
    this.imageryLayers.retireAll();
    this.dataSources.retireAll();
    this.entities.clearLocal();
  }

  private async disposeAllRuntimeResources(): Promise<void> {
    const previousScene = this.activeRuntimeScene;
    this.activeRuntimeScene = null;
    previousScene?.retire();
    await Promise.all([
      this.scene.primitives.disposeAllRuntime(),
      this.dataSources.disposeAllRuntime(),
      this.imageryLayers.disposeAllRuntime(),
      this.scene.disposeRuntimeTerrain(),
      previousScene ? this.transport.releaseRuntime(previousScene.id).catch(() => undefined) : Promise.resolve(),
    ]);
  }

  private async loadRuntimeScene(kind: "globe", options: GlobeWireOptions): Promise<SceneResource> {
    const resource = await this.transport.createRuntime(kind, options);
    try {
      const result = await this.applyScene(resource.id);
      this.transport.assertOpen();
      await this.disposeAllRuntimeResources();
      this.transport.updateConnectionScene(resource.id);
      this.currentMode = result.sceneMode;
      this.transport.clearPresentedFrameId();
      this.mountControls();
      this.scene.syncEnvironment();
      const handle = new SceneResource(resource.id, kind, () => this.enqueue(async () => {
        if (this.activeRuntimeScene === handle) await this.selectScene("empty");
      }));
      this.activeRuntimeScene = handle;
      return handle;
    } catch (error) {
      await this.transport.releaseRuntime(resource.id).catch(() => undefined);
      throw error;
    }
  }
}
