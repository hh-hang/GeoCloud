# 前端接入与调用方法

中文 | [English](FRONTEND.en.md)

本文介绍如何在业务项目中安装和使用 `@geocloud/web`，以及源码仓库自带示例工作台的用法。后端启动、数据准备与服务器部署见 [后端架构、部署与接口](BACKEND.md)。

`@geocloud/web` 的整体类层次与调用风格对齐 CesiumJS（采用 `Tileset3D`、`GeoMath` 等规避商标的通用命名；本包为独立云渲染实现，与 Cesium GS 无官方隶属或背书关系）。

---

## 安装与初始化

在业务前端项目中安装（也可在源码调试时直接指向本地目录 `../GeoCloud/web`）：

~~~powershell
npm install @geocloud/web
~~~

页面提供一个有高度的容器元素：

~~~html
<div id="map" style="height: 600px"></div>
~~~

~~~javascript
import { Viewer } from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080",
});
await viewer.init();
~~~

`new Viewer(container, options)` 接受容器元素、容器 ID 或 `null`（传 `null` 时通常配合自己的 `videoElement` 使用）。**仅构造对象不会申请视频会话，`await viewer.init()` 才开始建立信令/WebRTC 连接并创建地球。**

### 主要构造选项

- `httpBase`：GeoCloud 后端服务地址，省略时使用页面同域。网页与 API 不同域时，后端需通过 `-BindAddress 0.0.0.0` 与 `-AllowedOrigin` 允许该网页来源。
- `globe`：默认为 `true`（创建地球）；设为 `false` 保留空白画面，之后调用 `viewer.scene.createGlobe()`。
- `baseLayer`：接收 `ImageryLayer` 实例（如 `ImageryLayer.fromWorldImagery()` / `fromIonAssetId()` / `fromUrl()`）、`Promise<ImageryLayer>`，或传入 `false` 关闭默认底图。
- `terrain`：接收 `Terrain` 实例（如 `Terrain.fromWorldTerrain()` / `fromIonAssetId()` / `fromUrl()` / `fromEllipsoid()`）或 `Promise<Terrain>`。
- `initialScene`：已保存的场景 ID，指定后优先加载该场景。
- `videoElement`：业务页面自行提供的 `<video>` 元素。

### 生命周期

- `await viewer.init()`：申请托管会话、建立 WebSocket 信令与 WebRTC 连接、加载初始地球或场景（也可等待 `viewer.readyPromise`）。
- `await viewer.destroy()`：释放连接、归还服务槽位并清理临时资源；组件卸载时务必调用，重复调用可安全返回。
- `viewer.session`：当前会话信息副本（包含 `sessionId`、`token`、`wsPort`、`sceneId`、`sceneSharing`）。

> 源码仓库本地联调时，同源 HTML 页面也可直接从服务导入 `/web/dist/index.js`。

---

## 配置影像与地形

基础地球不依赖外部影像。按 CesiumJS 标准做法通过 `ImageryLayer` 与 `Terrain` 工厂方法配置（传入 `baseLayer: false` 可显式关闭底图）：

~~~javascript
import { ImageryLayer, Terrain, Viewer } from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080",
  baseLayer: ImageryLayer.fromWorldImagery(), // 或 ImageryLayer.fromUrl(...) / ImageryLayer.fromIonAssetId(2)
  terrain: Terrain.fromWorldTerrain(),        // 或 Terrain.fromUrl(...) / Terrain.fromEllipsoid()
});
await viewer.init();
~~~

- Cesium ion 令牌配置在服务端 `geocloud.local.env` 的 `GEOCLOUD_CESIUM_ION_TOKEN` 中。影像不可用时保留白色地表，地形不可用时回落到 WGS84 椭球。
- URL 影像采用瓦片模板，默认 `y` 使用 TMS 行号；URL 地形支持 quantized-mesh 的 `layer.json`。
- 自定义影像署名通过 `credit` 字段传入；页面通过 `viewer.on("imageryCredit", ...)` 获取署名并自行渲染。
- 运行时影像集合 `viewer.imageryLayers` 支持 `await viewer.imageryLayers.refresh()`、`await viewer.imageryLayers.add(ImageryLayer.fromUrl(...))` / `addImageryProvider(...)`、`remove(layer)`、`layer.setAlpha(opacity)`、`layer.setShow(visible)`、`raise(layer)` 与 `lower(layer)`。
- 运行时地形支持通过 `await viewer.scene.setTerrain(Terrain.fromWorldTerrain())`（或 `fromIonAssetId` / `fromUrl` / `fromEllipsoid`）动态切换。

---

## 核心值类型与坐标工具

`@geocloud/web` 内置轻量化值类型，按 CesiumJS 弧度/米标准换算（不依赖 WebGL）：

- `Cartesian3`：`Cartesian3.fromDegrees(lon, lat, height = 0)`、`fromRadians(...)`、`fromCartographic(...)`、`toCartographic(...)`、`distance(a, b)`
- `Cartographic`：`Cartographic.fromDegrees(lon, lat, height = 0)`、`fromCartesian(...)`（`longitude` / `latitude` 为弧度）
- `Cartesian2`：屏幕像素坐标 `new Cartesian2(x, y)`
- `HeadingPitchRange` / `HeadingPitchRoll`：局部方位/俯仰/距离与姿态角
- `GeoMath`：`toRadians(deg)`、`toDegrees(rad)`、`clamp(...)`、`equalsEpsilon(...)`
- `Color`：`Color.fromCssColorString(...)`、`Color.WHITE` 等常用颜色

---

## 地球、3D Tiles 与数据源

### 场景与坐标拾取（`viewer.scene`）

- `viewer.scene.globe`：当前地球状态对象。`globe.show` 默认 `true`；设为 `false` 只隐藏地球表面（椭球、地形和影像），已挂载的 3D Tiles 仍保留。`globe.showGroundAtmosphere` 控制地表大气与空气透视。`globe.enableLighting` 默认开启真实昼夜太阳/天空/月光联动，设为 `false` 切回全亮 GIS 模式。
- `viewer.shadows`（及 `viewer.scene.shadows`）：布尔开关（默认 `false`），开启后近地自动启用服务端太阳 3 级联软阴影，高轨自动停用。
- `viewer.scene.skyBox`：`SkyBox` 实例，支持 `show` 开关程序化深空星场与银道面微星群；自定义 6 面贴图 `sources` 会抛出 `UnsupportedError`。
- `viewer.scene.skyAtmosphere`：`SkyAtmosphere` 实例，支持 `show`、`atmosphereLightIntensity`、`hueShift`、`saturationShift`、`brightnessShift` 实时调节物理大气与 HG-Draine 太阳散射。
- `viewer.scene.moon`：`Moon` 实例，支持 `show` 开关实时月相与月球渲染。
- `viewer.scene.clouds` 默认开启。用 `coverage` 和 `density` 控制云量和密度，`altitude` 与 `thickness` 分别指定积云底部海拔和云层厚度（米），`shadowStrength` 控制地表云影。设置 `viewer.clock.shouldAnimate = true` 后，云和云影会随模拟时间移动，`windSpeed` 指定赤道处的风速（米/秒）。相机升至约 35 千米时云和云影开始淡出，约 90 千米以上不再显示。

`coverage` 默认值为 `0.36`，用于较晴朗的零散积云效果。`coverage` 调节原来的程序化生成阈值，不是经过标定的天空覆盖百分比。积云的云形和光照保持原样，云量不再按纬度、海陆或千公里阴晴区增减。固定 `viewer.clock.currentTime` 时天气保持不变，推进时间时云会平流并缓慢演化，`windSpeed = 0` 仅停止风向平流。该效果不代表指定地点的实况天气。
- `viewer.scene.fog`：`Fog` 实例，支持 `enabled`、`density` 与贴地指数高度雾（`heightFogDensity`、`heightFogFalloff`、`heightFogBaseHeight`、`heightFogMaxOpacity`）。
- `viewer.scene.postProcessStages`：`PostProcessStages` 实例，内置 `bloom`、`lightShafts`（丁达尔光束）、`lensFlare`（6 角星芒与淡雅镜头鬼影）与 `autoExposure`（HDR 对数亮度自动曝光与 `exposureBias`）；`add(...)` 自定义 WebGL Shader 阶段会抛出 `UnsupportedError`。
- `viewer.clock`：`Clock` 实例（配合 `JulianDate`），支持 `currentTime`、`multiplier`、`shouldAnimate` 驱动远端真实日月位置与星空自转。
- `viewer.scene.createGlobe(options?)`：返回 `Promise<SceneResource>`，在当前会话创建临时地球（`options` 接受 `baseLayer`、`terrain`）。
- `viewer.scene.clear()`：切换到空白画面。
- `viewer.scene.select(sceneId)`：加载已保存场景；独立会话模式下沿用当前视频连接，返回 `{ activeId, sceneReplaced, ... }`。
- `await viewer.scene.pick(new Cartesian2(x, y))`：对准画面像素坐标发送异步拾取请求，返回包含 `cartesian`（`Cartesian3`）、`cartographic`（`Cartographic`）、`kind`（`tileset`/`dem`/`ellipsoid`）的对象，未命中返回 `undefined`（同时触发 `picked` 事件）。

### 动态 3D Tiles（`Tileset3D` + `viewer.scene.primitives`）

使用静态异步工厂创建 `Tileset3D`（`fromPath` 相对于服务端 `ContentRoot`，`fromUrl` 需后端启用 `-AllowedAssetOrigin`，`fromIonAssetId` 使用服务端 `GEOCLOUD_CESIUM_ION_TOKEN`，`fromLayerId` 指向已保存场景内预登记图层），再添加到 `viewer.scene.primitives`：

~~~javascript
import { Tileset3D } from "@geocloud/web";

const tileset = await Tileset3D.fromPath("buildings/tileset.json");
await viewer.scene.primitives.add(tileset);
await viewer.flyTo(tileset); // 根据服务端返回的包围球居中聚焦，Promise 在飞行结束时兑现

// 动态显隐或调整高程偏移（米）
await tileset.setShow(false);
await tileset.setShow(true);
// await tileset.setHeightOffset(-220);

// 移除瓦片（保留地球）
await viewer.scene.primitives.remove(tileset);
~~~

### 矢量数据源（`GeoJsonDataSource` + `viewer.dataSources`）

支持通过 `GeoJsonDataSource.load(urlOrGeoJson)`（加载启用来源 URL 或内联 GeoJSON 对象）、`fromPath(path)`（服务端 `ContentRoot` 矢量文件）或 `fromLayerId(layerId)`（已保存场景预设图层）创建数据源，并由 `viewer.dataSources` 管理加载、显隐与销毁：

~~~javascript
import { GeoJsonDataSource } from "@geocloud/web";

const ds = await GeoJsonDataSource.load({
  type: "FeatureCollection",
  features: [/* ... */],
});
await viewer.dataSources.add(ds);
await ds.setShow(false);
await viewer.dataSources.remove(ds); // remove(ds, true) 或 ds.destroy() 会彻底释放服务端资源

const zone = await GeoJsonDataSource.load({
  type: "FeatureCollection",
  features: [],
}, { clampToGround: false });
await viewer.dataSources.add(zone);
const device = await viewer.entities.add({
  name: "设备",
  position: Cartesian3.fromDegrees(112.94, 28.23, 20),
  point: { pixelSize: 12, color: Color.YELLOW },
  properties: { status: "online" },
});
await device.update({ point: { pixelSize: 12, color: Color.RED } });
await viewer.zoomTo(device);
~~~

### 边界与未接通接口

- 同一路视频会话可以同时挂载多个动态 3D Tiles。同一数据源重复挂载返回 `tileset-already-active`。地形仍然只有一个活动来源。
- 切换场景或清空场景后，旧场景挂载的 `Tileset3D`、`ImageryLayer` 与 `GeoJsonDataSource` 句柄会自动失效（`isDestroyed()` 变为 `true`）。
- `entities.add` 可创建点、标注、线、面，以及带位置、朝向和缩放的静态 glTF/GLB。模型用 `model: { url }` 或 `{ path }`，先登记为会话资源，DataChannel 只传资源编号。`runAnimations` 会明确拒绝。拾取命中模型锚点，不是三角网格。矩形、圆/椭圆、拉伸面、盒体、圆柱/圆锥和椭球使用同一套颜色、轮廓和高度模式。矩形坐标用弧度（`Rectangle.fromDegrees`）。绝对高度下 `extrudedHeight` 是顶面椭球高；贴地时它是底面之上的厚度。盒体、圆柱和椭球的拾取是投影包围半径，不是三角网格。`granularity` 等未实现参数会明确拒绝。`GeoJsonDataSource.load` / `fromPath` 会把 GeoJSON 放进该数据源自己的 `entities`。`clampToGround: true` 按当前地形采样，采样不到时返回 `height-unavailable`，不会把高度 0 当成贴地成功。点的 `pixelSize`，以及未写单位的折线宽度和轮廓宽度，按屏幕像素绘制，缩放时大小不变。`widthUnit` 或 `outlineWidthUnit` 为 `"metres"` 时按世界米宽绘制。
- 实体命令返回 `phase: "ready"` 表示节点已进入场景图，`presented: false` 表示这还不是画面已呈现。`camera.flyTo` 在飞行结束时返回 `true`，被新的相机命令或用户操作打断时返回 `false`。`duration` 省略或为 0 时立即到位。
- `scene.pick` 在原有经纬度字段上增加 `object`（实体 id、数据源、属性和 `presentedFrameId`）。过期帧失败，不会改用最新相机。
- 多边形拾取按经纬度平面判断，不支持跨 180 度经线，纬度绝对值超过 85 度的线面会被拒绝。点可以使用到 ±90 度。图标 `billboard.image` 暂不支持。

---

## 相机与屏幕事件控件

### 相机控制（`viewer.camera`）

- `await viewer.camera.flyTo({ destination, orientation?, duration? })`：观察点是 `Cartesian3` 或 `Cartographic`。正的椭球高用作观察距离，目标高度按地表处理。`duration` 为 0 到 30 秒；省略或 0 表示立即到位。返回 `true` 表示飞完，`false` 表示被取消。
- `await viewer.flyTo(target, { offset?, duration? })` / `await viewer.zoomTo(target, { offset? })`：目标可以是实体、实体数组、`EntityCollection`、`GeoJsonDataSource`、`CustomDataSource` 或 `Tileset3D`。`zoomTo` 立即到位。模型按锚点和缩放估算距离，不是网格包围盒。
- `await viewer.camera.setView({ destination, orientation? })`：立即切换视角。传入 `duration` 会拒绝。
- `await viewer.camera.lookAt(targetCartesian3, new HeadingPitchRange(heading, pitch, range))`：以目标点为中心设置观察距离与方向，返回时姿态已经写入。
- `viewer.camera.position` / `viewer.camera.positionCartographic`：由服务端每帧同步回传的当前实时相机位姿（首帧前为 `undefined`），变更时触发 `viewer.camera.changed` 与 `viewer.on("cameraChanged", ...)`。
- `camera.orbit(dYaw, dPitch)` / `camera.zoom(factor)` / `camera.pan(eastM, northM)`：相对旋转、缩放与平移。
- `await viewer.scene.cartesianToCanvasCoordinates(cartesian, presentedFrameId?)`：把世界坐标换成该呈现帧在视频元素上的像素。省略帧号时用最近一帧。未知帧或点在相机后方会失败，不会改用更新的相机。
- `flyTo` / `setView` / `lookAt` / `zoomTo` 的 Promise 表示姿态已经写入，或飞行已经结束、取消。`orbit` / `zoom` / `pan` 仍在命令发出后返回。这些结果都不表示新的视频帧已经呈现。

### 屏幕相机控制器与屏幕事件（`ScreenSpaceCameraController`）

- 默认通过 `viewer.scene.screenSpaceCameraController` 对齐 CesiumJS 3D 球面交互规范：
  - **左键拖拽**：绕地球旋转（光标下方地表锁点跟踪）
  - **右键拖拽 / 滚轮 / 双指捏合**：沿光标方向缩放
  - **中键拖拽 / Ctrl+左键或右键 / 双指上下滑动**：围绕光标锚点俯仰倾斜与环绕
  - **Shift+左键拖拽**：固定相机位置原地环视
- 支持动态调整开关（`enableInputs`、`enableRotate`、`enableZoom`、`enableTilt`、`enableLook`、`enableCollisionDetection`）、惯性阻尼（`inertiaSpin`、`inertiaZoom`）、距离限制（`minimumZoomDistance`、`maximumZoomDistance`、`minimumCollisionTerrainHeight`）以及自定义按键映射（`CameraEventType`、`KeyboardEventModifier`）：

~~~javascript
import { CameraEventType } from "@geocloud/web";

const controller = viewer.scene.screenSpaceCameraController;
controller.rotateEventTypes = CameraEventType.RIGHT_DRAG;
controller.minimumZoomDistance = 50;
controller.inertiaSpin = 0.85;
~~~

- 支持使用 `ScreenSpaceEventHandler(viewer.scene.canvas)` 监听 `LEFT_CLICK`、`LEFT_DOUBLE_CLICK`、`RIGHT_CLICK`、`MOUSE_MOVE` 等，回调参数带有 `position: Cartesian2`，方便直接联动 `viewer.scene.pick(movement.position)`：

~~~javascript
import { ScreenSpaceEventHandler, ScreenSpaceEventType } from "@geocloud/web";

const handler = new ScreenSpaceEventHandler(viewer.scene.canvas);
handler.setInputAction(async ({ position }) => {
  const picked = await viewer.scene.pick(position);
  if (picked) console.log(picked.longitudeDeg, picked.latitudeDeg, picked.height);
}, ScreenSpaceEventType.LEFT_CLICK);
~~~

---

## 事件订阅与手动直连

使用 `viewer.on(name, callback)` 订阅，`viewer.off(name, callback)` 取消：

- `connected`：`{ sessionId }`
- `disconnected`：`{ reason }`
- `framePresented`：`{ presentedFrameId }`
- `cameraChanged`：`{ position, longitudeDeg, latitudeDeg, height, rangeM }`
- `picked`：拾取结果原始载荷
- `layerChanged`：图层操作结果或目录清单
- `qualityChanged`：视频质量状态
- `imageryCredit`：影像来源署名
- `performanceUpdated`：渲染性能信息
- `error`：`{ error }`

> 注：`layerAdded`、`layerRemoved` 当前未形成独立运行时通知，不作为可依赖事件。

通常使用 `init()` 托管连接；若调用方已有信令端口/URL 与口令，可配置 `wsPort`（或 `wsUrl`）与 `token` 后调用 `viewer.connect()`（可选 `sessionId`、`iceServers`；直连模式不提供托管临时资源接口）。

---

## 持久化管理客户端（`GeoCloudClient`）

如果需要在后端 `CatalogFile` 中登记可复用的数据集与场景记录，可使用 `GeoCloudClient`（`new GeoCloudClient({ httpBase? })` 本身不发请求，具体字段与冲突规则见 [REST 接口](BACKEND.md#rest-接口)）：

- `datasets.list / get / register / save / remove`
- `scenes.list / get / create / save / remove`

~~~javascript
import { GeoCloudClient, Viewer } from "@geocloud/web";

const client = new GeoCloudClient({ httpBase: "http://127.0.0.1:8080" });
await client.datasets.register({ id: "city-tiles", kind: "tileset", path: "buildings/tileset.json" });
await client.scenes.create({
  id: "city",
  mode: "globe",
  layers: [{ id: "buildings", datasetId: "city-tiles", runtime: true }],
});

const viewer = new Viewer("map", { httpBase: "http://127.0.0.1:8080", initialScene: "city" });
await viewer.init();
~~~

---

## 示例工作台（源码仓库）

在源码仓库根目录启动 `.\scripts\run_geocloud.ps1` 后，打开 `http://127.0.0.1:8080/` 即可使用示例工作台。

右上角「环境」面板可开关天空大气、地表大气、体积云、光照和太阳阴影。前四项默认开启，太阳阴影默认关闭。断开连接时控件禁用，重新连接后按面板当前选择写回会话。

右上角「时间 · UTC+0」面板通过 `viewer.clock` 控制仿真。日期和时分秒输入、单日滑块、播放暂停、1×～3600× 倍速及「回到现在」均使用 UTC+0，不提供时区切换。拖动滑块或编辑日期时间会暂停，播放跨午夜自动换日。「回到现在」定位当前 UTC 时刻并暂停。切换示例时暂停播放，断连时禁用控件，重新连接后读取新会话时钟。面板可折叠，移动端使用紧凑布局。

每个示例都是完整 HTML 文件（包含样式与内联 `<script type="module">`），也可以直接在服务地址后加文件名访问（如 `http://127.0.0.1:8080/tileset.html`）：

| 示例 | 源码 |
| --- | --- |
| Cesium 影像地球 | [globe.html](../examples/globe.html) |
| 全球地形 | [terrain.html](../examples/terrain.html) |
| 3D Tiles | [tileset.html](../examples/tileset.html) |
| 矢量与标注 | [geojson.html](../examples/geojson.html) |

> 如部署了外部 MapGIS / GDAL 矢量转换 sidecar（`GEOCLOUD_MAPGIS_SIDECAR_URL`，默认 `http://127.0.0.1:5055`），可直接访问独立页面 [vector-import.html](../examples/vector-import.html) 进行上传预览与格式导出。

启动时可用 `-Example globe` 指定初始场景，地址后加 `?fit=1` 进入纯画面模式。[场景配置](../examples/config/scenes.json) · [数据源配置](../examples/config/datasets.json)
