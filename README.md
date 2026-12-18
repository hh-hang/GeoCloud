# GeoCloud

中文 | [English](README.en.md)

**服务端三维地理空间云渲染框架**——后端基于 **Vulkan / VSG** 与 **Cesium Native** 在 GPU 完成地球、地形、3D Tiles 与矢量实体渲染，经 **NVIDIA NVENC** 或 **AMD AMF** 硬件编码并通过 **WebRTC** 实时推流；前端 `@geocloud/web` 提供贴近 **CesiumJS** 使用习惯的轻量 TypeScript API，无需在浏览器加载 WebGL 引擎或传输原始三维数据。

> [!NOTE]
> 本项目目前处于早期实验与快速演进阶段（`0.x`）。核心云渲染链路与基础三维能力已可完整运行，适合用于学习、技术研究与原型验证；接口与配置格式仍可能随版本发生不兼容调整，暂不建议直接用于关键生产环境。欢迎试用、交流与共建。

```text
Vulkan / VSG + Cesium Native  ──▶  CUDA + NVENC (NVIDIA) / AMF (AMD)  ──▶  WebRTC  ──▶  @geocloud/web (Browser)
```

| 全球影像 | 全球 3D 地形 |
| :---: | :---: |
| ![Globe](examples/screenshots/globe.jpg) | ![Terrain](examples/screenshots/terrain.jpg) |
| **3D Tiles** | **矢量与三维实体** |
| ![3D Tiles](examples/screenshots/tileset.jpg) | ![GeoJSON & Entities](examples/screenshots/geojson.jpg) |

## 快速开始

### 1. 启动后端渲染服务

运行环境要求：**Windows x64**、兼容的 NVIDIA 或 AMD GPU 及驱动、**Python 3**、**Microsoft Visual C++ x64 运行库**。

- **直接部署（推荐）**：从 **GitHub Releases** 下载 `GeoCloud-win-x64.zip` 解压，将 `geocloud.local.env.example` 复制为 `geocloud.local.env` 并填写配置（如 `GEOCLOUD_CESIUM_ION_TOKEN`），在解压目录执行：

  ~~~powershell
  .\scripts\run_geocloud.ps1
  ~~~

- **源码调试与示例工作台**：完成本地源码编译后，在仓库根目录执行 `.\scripts\run_geocloud.ps1` 并访问 http://127.0.0.1:8080/ 。源码仓库默认挂载示例工作台；Release 纯后端运行包不含示例与演示数据，直接以纯净渲染服务启动。源码编译与多代 CUDA 架构打包步骤见 [后端架构、部署与接口](docs/BACKEND.md)。

### 2. 前端业务接入

在业务前端项目中安装 [`@geocloud/web`](https://www.npmjs.com/package/@geocloud/web) 并初始化 `Viewer`：

~~~powershell
npm install @geocloud/web
~~~

~~~javascript
import { ImageryLayer, Terrain, Tileset3D, Viewer } from "@geocloud/web";

const viewer = new Viewer("map", {
  httpBase: "http://127.0.0.1:8080",
  baseLayer: ImageryLayer.fromWorldImagery(),
  terrain: Terrain.fromWorldTerrain(),
});
await viewer.init();

// 动态加载 3D Tiles 并定位（path 相对于服务端 ContentRoot）
const tileset = await Tileset3D.fromPath("buildings/tileset.json");
await viewer.scene.primitives.add(tileset);
await viewer.flyTo(tileset);
~~~

不传 `baseLayer` / `terrain` 时，默认创建白色 WGS84 椭球地球，无外部网络也能离线启动。

## 当前能力与边界

- **多路会话**：单服务最多支持 2 路独立地球场景、相机和 WebRTC 视频连接（`MaxSessions` 为 `1` 或 `2`），共享同一 GPU 设备；暂未提供多 GPU 或集群调度。
- **地球、影像与地形**：支持初始化和运行时动态增删、排序、调透明度与显隐的多层影像（`viewer.imageryLayers`），以及运行时切换全球地形（`viewer.scene.setTerrain`）；影像/地形不可用时自动回落到白色地表或 WGS84 椭球。
- **3D Tiles、矢量与实体**：支持动态挂载、显隐与移除多份 `Tileset3D` 及 `viewer.flyTo(tileset)`；支持 `GeoJsonDataSource`、`CustomDataSource` 与 `viewer.entities`（点、标注、折线、多边形、拉伸体、盒体、圆柱、椭圆/圆、球体等），支持对象改色、移动、删除、属性读取及基于已呈现画面的坐标/对象拾取；多路会话实体彼此隔离。
- **天空、体积云与时间轴**：支持 `viewer.clock` 驱动日月星历与光照变化；体积云默认开启，可通过 `viewer.scene.clouds` 调节云量、密度、高度、厚度、风速与地表云影（详见 [前端接入与调用方法](docs/FRONTEND.md)）。
- **编码与网络**：支持 NVIDIA NVENC 与 AMD AMF 硬件编码，自动协商 H.265 / H.264，支持 720p / 1080p、30 / 60 FPS 上限与可选 TURN 中继。
- **明确边界**：暂不支持顶点编辑与空间量测工作流、场景持久化中的实体恢复、客户端逐帧 `CallbackProperty` 以及自定义 WebGL 着色器（不支持的接口会显式抛出 `UnsupportedError`）。

## 目录结构

- `web/`：浏览器 SDK `@geocloud/web` 源码、类型定义、单元测试与单文件打包产物。
- `examples/`：源码仓库内置示例工作台与单页演示（不打入纯后端 Release 包）。
- `include/geocloud/`、`src/`：C++ 引擎头文件与 Vulkan / VSG / CUDA / NVENC / AMF / Cesium Native 后端源码。
- `scripts/`：依赖安装、CMake 构建、Python 控制面服务、打包与 OpenAPI 生成脚本。
- `assets/`：仅供示例工作台与单元测试使用的演示数据。
- `tests/`：REST API、运行时、浏览器端到端与 C++ 原生单元测试。
- `licenses/`：第三方开源许可与算法引用声明。

## 文档导航

- [前端接入与调用方法](docs/FRONTEND.md)：`@geocloud/web` 安装、Viewer / Scene / Camera / Entities API、事件与示例工作台说明。
- [后端架构、部署与接口](docs/BACKEND.md)：进程分工、源码编译、纯后端打包部署、环境变量、REST API（[OpenAPI](docs/openapi.json)）与 C++ SDK。
- [第三方许可与致谢](licenses/THIRD_PARTY_NOTICES.md)：第三方开源组件许可与渲染算法学术参考说明。

## 许可与声明

本项目采用 [MIT 许可](LICENSE) 开源；第三方依赖与演示数据遵循各自许可与署名要求。

GeoCloud 为独立开源项目，与 Cesium GS, Inc. 无隶属、合作或官方背书关系。Cesium® 与 CesiumJS 为 Cesium GS, Inc. 的注册商标，本文中提及仅用于说明后端所使用的开源依赖（Cesium Native，Apache-2.0）以及前端 SDK 的 API 设计风格参考。
