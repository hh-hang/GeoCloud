# @geocloud/web

GeoCloud 浏览器端 TypeScript / JavaScript SDK，通过 WebRTC 视频流与 DataChannel 连接远端 GeoCloud GPU 渲染服务，在页面中呈现地球、地形、3D Tiles 与矢量实体并发送交互指令。API 设计风格参考 CesiumJS（采用 `Tileset3D`、`GeoMath` 等规避商标的通用命名；本包为独立云渲染实现，与 Cesium GS, Inc. 无官方隶属或背书关系）。

> 当前处于早期实验与快速演进阶段（`0.3.0`），使用前需在服务器或本机预先启动 GeoCloud 后端渲染服务。

## 安装

```bash
npm install @geocloud/web
```

## 快速接入

```javascript
import {
  Cartesian3,
  ImageryLayer,
  Terrain,
  Tileset3D,
  Viewer,
} from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080", // GeoCloud 后端服务地址，同源部署可省略
  baseLayer: ImageryLayer.fromWorldImagery(),
  terrain: Terrain.fromWorldTerrain(),
});

await viewer.init();

// 动态叠加 3D Tiles 并定位（path 相对于服务端 ContentRoot，或改用 Tileset3D.fromUrl）
const tileset = await Tileset3D.fromPath("buildings/tileset.json");
await viewer.scene.primitives.add(tileset);
await viewer.flyTo(tileset);

// 释放资源与会话
// await viewer.scene.primitives.remove(tileset);
// await viewer.destroy();
```

## 主要导出

- `Viewer`：核心入口门面（`init()` / `connect()` / `destroy()`、`flyTo()`、`scene`、`camera`、`clock`、`shadows`、`imageryLayers`、`dataSources`、`entities`）。
- **核心数学与值类型**：`Cartesian2`、`Cartesian3`、`Cartographic`、`HeadingPitchRange`、`HeadingPitchRoll`、`Rectangle`、`GeoMath`、`Color`、`JulianDate`、`Clock`。
- **场景与图层**：`Scene`、`Globe`（`show` / `showGroundAtmosphere` / `enableLighting`）、`SkyBox`、`SkyAtmosphere`、`Moon`、`Clouds`（3D 体积云与地表云影，默认开启）、`Fog`（空气透视与指数高度雾）、`PostProcessStages`（`bloom` / `lightShafts` / `lensFlare` / `autoExposure`）、`PrimitiveCollection`、`Tileset3D`、`ImageryLayer`、`ImageryLayerCollection`、`Terrain`。
- **矢量与实体**：`Entity`、`EntityCollection`、`CustomDataSource`、`GeoJsonDataSource`、`DataSourceCollection`。
- **交互与拾取**：`Camera`（`flyTo` / `setView` / `lookAt` / `orbit` / `zoom` / `pan`）、`ScreenSpaceCameraController`、`CameraEventType`、`KeyboardEventModifier`、`ScreenSpaceEventHandler`、`ScreenSpaceEventType`。
- **服务管理**：`GeoCloudClient`（管理后端注册表 `/api/datasets` 与 `/api/scenes`）。

完整的接口文档与环境参数说明见仓库 [docs/FRONTEND.md](https://github.com/hh-hang/GeoCloud/blob/main/docs/FRONTEND.md)。

## 跨域与网络前提

当业务前端与 GeoCloud 后端不同源时，后端启动需通过 `-BindAddress 0.0.0.0` 与 `-AllowedOrigin` 放行前端来源，并确保放行 HTTP、WebSocket 信令及 WebRTC UDP 媒体端口（公网环境建议搭配 HTTPS/WSS 反向代理与 TURN）。
