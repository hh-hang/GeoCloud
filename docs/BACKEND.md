# 后端架构、部署与接口

中文 | [English](BACKEND.en.md)

本文介绍 GeoCloud 后端的进程分工、环境依赖、源码构建、纯后端打包部署、REST 接口以及 C++ 嵌入式 SDK。前端接入与调用方法见 [前端接入与调用方法](FRONTEND.md)。

---

## 架构与进程分工

数据加载、场景计算、GPU 渲染与视频编码全部位于服务器；浏览器只负责视频解码、控制交互与业务 UI。

- **Python 控制面**（[geocloud_service.py](../scripts/geocloud_service.py)）：提供 HTTP/REST 接口、托管静态页面（可选）、维护最多 2 个会话槽位、管理持久化注册表与临时资源、守护原生 worker 进程并按需签发 TURN 临时凭据。
- **C++ 原生引擎**（`geocloud_server.exe`，入口见 [main.cpp](../src/render/main.cpp)）：持有单个 Vulkan 设备与提交队列，负责 Cesium Native 地球/地形/影像/3D Tiles 调度、VSG 离屏渲染、硬件视频编码（NVIDIA CUDA/NVENC 或 AMD AMF Vulkan 双后端自动切换）与 WebRTC 推流。
- **外部矢量转换 sidecar**（可选）：控制面预留了 `/api/vector-import/*` 代理接口，可对接外部运行的 MapGIS / GDAL 转换服务，默认转发至 `http://127.0.0.1:5055`（通过 `GEOCLOUD_MAPGIS_SIDECAR_URL` 配置）。
- **C++ 嵌入式接口层**：`include/geocloud/` 提供嵌入式引擎门面、场景文档和编译期插件扩展（与 HTTP 在线接口各自独立）。

### 一路 Viewer 与一路视频

- 托管 `Viewer` 在 `init()` 时占用 1 个槽位（单服务最多 2 路）。独立模式下，每路拥有自己的基础场景、相机、编码器和 WebRTC 连接，切换场景沿用当前视频连接；Shared 模式保留共享基础场景用于对照测试。
- 临时资源由 [geocloud_runtime.py](../scripts/geocloud_runtime.py) 管理，不进入持久化注册表，切换或销毁后自动清理。持久化数据集与场景由 [geocloud_catalog.py](../scripts/geocloud_catalog.py) 原子写入 `CatalogFile`（一个文件由一个服务进程管理）。

### 渲染链路与实时协议

服务端在半分辨率下对球壳内的积云做光线步进，结合实时天空光照和空气透视，重投影上一帧并按场景深度上采样。云体与地表云影共享随模拟时间移动的天气场。相机高度超过约 35 千米后云层逐渐淡出。初始化后，相机达到约 90 千米、关闭云层或将云量或密度设为零时，服务端跳过云层步进、时域降噪与历史回写。

工作台的 UTC+0 时间面板复用现有 `setEnvironment` 时钟字段。播放由后端推进，面板根据时钟参数本地推算控制时间，仅在用户操作时同步时间位置，不按界面刷新频率发送控制请求。显示的是仿真控制时间，视频会受到渲染与传输延迟影响。该面板不增加 REST 接口或资源 schema。

空气透视在查找表最后一个有效距离样本之前，连续混合查表结果与实时积分，避免固定距离的圆弧色差。两条路径使用相同的散射相位与光照强度，查找表积分在地球表面停止。

C++ 与浏览器 SDK 的默认云量控制值统一为 `0.36`。该默认值按近地与云上实拍选择，目标是较晴朗的零散积云效果，尚未按观测云量标定。积云的生成阈值、云形、光照以及卷云条带保持原样。云量不再按纬度、海陆或千公里阴晴区增减，各处使用同一套局地天气。固定模拟时间可复现天气，时间推进时天气平流并缓慢演化。以上均为程序化近似，不是气象预报或观测数据，`coverage` 不保证等于实际覆盖百分比。

第三方依赖许可与署名说明见 `licenses/THIRD_PARTY_NOTICES.md`；纯后端运行时包不需要 `assets/`。

Cesium Native 选择和加载地球、地形、影像与在线瓦片 → VSG/Vulkan 离屏渲染 RGBA → NVIDIA 路径经 CUDA 转 NV12 + NVENC 编码，AMD 路径经 AMF Vulkan VideoConverter 转 NV12 + AMF 硬件编码（H.265/H.264）→ WebRTC 发送。浏览器按解码能力协商，服务端 `-Resolution` 和 `-FPS` 为上限，可通过 `-VideoBackend auto|nvenc|amf` 或 `GEOCLOUD_VIDEO_BACKEND` 指定编码后端。

WebSocket 承载 SDP / ICE 信令；场景与相机交互走标签为 `camera` 的 DataChannel JSON 消息（协议解析见 [geo_control_protocol.h](../src/geo/geo_control_protocol.h)、[geo_layer_protocol.h](../src/geo/geo_layer_protocol.h)）：
- 客户端发送：`geo-scene`、`geo-camera`（`flyTo`/`setView`/`lookAt`/`orbit`/`zoom`/`pan`，含 `heading`/`pitch`/`duration`；带 `requestId` 时回 `geo-camera-result`，飞行动画结束为 `complete`、被打断为 `cancelled`。`worldToWindow` 用指定 `presentedFrameId` 的相机把 ECEF 投到该帧像素）、`geo-pick`（`requestId` + `presentedFrameId` + 归一化坐标）、`geo-layer`（`addTileset`/`removeTileset`/`setHeightOffset`/`setTilesetVisible`、`addImagery`/`removeImagery`/`setImageryVisible`/`setOpacity`/`move`、`setTerrain`、矢量 `addVector`/`removeVector`/`add`/`remove`/`setVisible`/`list`）。
- 服务端返回：`geo-scene-result`、`geo-layer-result`、`geo-layer-catalog`、`geo-pick-result`、`presented-frame`（含相机位姿）、`quality-state`、`geo-imagery-credit`、`render-stats`。

---

## 环境与依赖

### 目标服务器运行时要求

仅运行打包后的纯后端部署包，只需要：
- **操作系统**：Windows x64
- **硬件与驱动**：兼容的 NVIDIA GPU（支持 CUDA 12 / NVENC）或 AMD Radeon GPU（驱动自带 `amfrt64.dll` / AMF 运行时）
- **基础软件**：Python 3、Microsoft Visual C++ x64 运行库

### 源码构建额外依赖

需要从源码编译时，另需 Git、Visual Studio（C++ 桌面开发工作负载）、CMake、Node.js（重新构建 `web/` 时需要）。
- **启用 NVIDIA NVENC 后端时**另需：CUDA Toolkit 与 NVIDIA Video Codec SDK（`-SdkRoot`）。
- **仅在 AMD GPU 开发机编译时**：无需 CUDA Toolkit 与 NVIDIA Video Codec SDK，传 `-WithoutCuda`（或省略 `-SdkRoot` 自动回落）即可直接编出 AMD AMF 版本；AMF 头文件由 `scripts/install_deps.ps1` 自动拉取到 `.local-deps/amf`（MIT 许可，亦可通过 `-AmfRoot` 指定路径）。

核心 C++ / Web 依赖清单（由根 `vcpkg.json`、`scripts/install_deps.ps1` 与 `scripts/build_cesium_native.ps1` 锁定版本；运营侧 3D Tiles 数据不打入发布包）：

| 依赖 | 作用 | 常见许可 |
| --- | --- | --- |
| Vulkan | GPU 渲染设备与管线 | Khronos / Apache-2.0 |
| VSG / vsgXchange | 场景图 / glTF | MIT |
| CUDA + NVENC（可选） | NVIDIA 显存互操作 / 视频硬编码 | NVIDIA |
| AMD AMF Headers（可选，自动拉取） | AMD Vulkan 色彩转换 / 视频硬编码（运行时调用驱动 `amfrt64.dll`） | MIT |
| LibDataChannel | WebRTC 媒体与数据通道 | MPL-2.0 |
| Cesium Native（可选） | 地球、地形、3D Tiles 调度 | Apache-2.0 |
| GDAL（+ PROJ） | GeoTIFF / 坐标系与矢量 | MIT/X 等 |
| Draco | 网格解码 | Apache-2.0 |
| GeographicLib / nlohmann_json | 大地测量坐标 / JSON | MIT |
| TypeScript（仅开发） | 构建 `@geocloud/web` | Apache-2.0 |

---

## 源码构建与验证

### 编译后端

首次安装依赖（含 vcpkg 与 Cesium Native）并编译 `geocloud_server`：

~~~powershell
# NVIDIA（同时编入 NVENC + AMF 双后端，运行时自动选卡）
.\scripts\build.ps1 -Setup -SdkRoot 'C:\SDK\Video_Codec_SDK'

# AMD 开发机（无需 CUDA / NVENC SDK，仅编 AMF 后端）
.\scripts\build.ps1 -Setup -WithoutCuda
~~~

- **日常增量编译服务端**（只编 `geocloud_server.exe`，不编测试程序）：
  ~~~powershell
  .\scripts\build.ps1 -BuildOnly -Target geocloud_server
  ~~~
- **重新配置工程**（如更换目标 GPU CUDA 架构时）：
  ~~~powershell
  .\scripts\build.ps1 -ConfigureOnly -SdkRoot 'C:\SDK\Video_Codec_SDK' -CudaArchitectures '89'
  .\scripts\build.ps1 -BuildOnly -Target geocloud_server
  ~~~
  `BuildDir`、`VcpkgRoot`、`AmfRoot`、`Generator`、`CesiumRoot`、`InstalledDir`、`UseInstalledDependencies`、`WithoutCesium`、`WithoutCuda`、`WithoutAmf` 保留配置用途；省略 `-Target`（非 `-Setup`）时按 CMake 默认目标全量构建（包含 C++ 单元测试）。

### 构建浏览器包（修改 `web/src/` 后）

~~~powershell
npm ci --prefix web
npm run build --prefix web
~~~

### 自动化检查与视频验收

CPU 侧回归测试无需 GPU 服务即可运行（Windows 可将 `python` 替换为 `py -3`）：

~~~powershell
.\tests\build_script_test.ps1
python -B tests/geocloud_api_test.py
python -B tests/geocloud_runtime_test.py
python -B scripts/generate_openapi.py --check
npm test --prefix web
~~~

浏览器端到端视频验收需先启动一个带两路空闲槽位的服务：

~~~powershell
$env:GEOCLOUD_TEST_URL = 'http://127.0.0.1:8080'
npm run test:viewer --prefix web
npm run test:browser --prefix web
npm run test:atmosphere --prefix web
npm run test:time-controls --prefix web
npm run test:time-controls:live --prefix web
~~~

可通过 `GEOCLOUD_TEST_VECTOR` 指定自定义矢量路径、`GEOCLOUD_TEST_TILESET` 指定已启用的 3D Tiles URL 数据源。

---

## 纯后端打包与服务器部署

> 若直接使用 **GitHub Releases** 发布的 `GeoCloud-win-x64.zip`，解压后可直接跳过第 1 步，从第 2 步配置 `geocloud.local.env` 开始部署。

### 1. 打出纯后端运行包

跨电脑分发前，先用显式 `-CudaArchitectures`（不能为 `native`）配置并编译 Release，再运行 [package_geocloud.ps1](../scripts/package_geocloud.ps1)。推荐传入多代架构（含 `90` PTX 向上兼容）：

~~~powershell
.\scripts\build.ps1 -ConfigureOnly -CudaArchitectures '75;86;89;90'
.\scripts\build.ps1 -BuildOnly -Target geocloud_server
.\scripts\package_geocloud.ps1 -Output 'D:\GeoCloudDeploy'
~~~

常见目标显卡代号（支持英文分号同时兼容多代，如 `'86;89'`）：

| `-CudaArchitectures` | 架构 | 常见 NVIDIA 显卡 |
| --- | --- | --- |
| `'75'` | Turing | RTX 20 系、Tesla T4 |
| `'80'` | Ampere | A100 |
| `'86'` | Ampere | RTX 30 系、A10、A40 |
| `'89'` | Ada Lovelace | RTX 40 系、L4、L40 |
| `'90'` | Hopper | H100 |

输出目录只包含纯后端核心运行时：`build\Release\`（`geocloud_server.exe` 及必需 `.dll`）、`scripts\`、`runtime-data\`（PROJ/GDAL 数据）、`licenses\` 与 `geocloud.local.env.example`（不含 `web/`、`examples/`、`assets/` 与 `docs/`）。

### 2. 配置 `geocloud.local.env` 与数据目录

在运行根目录将 `geocloud.local.env.example` 复制为 `geocloud.local.env`。**所有常用部署配置（绑定地址、端口、分辨率、帧率、数据目录、跨域来源、`GEOCLOUD_CESIUM_ION_TOKEN`、TURN 中继）均可在该文件统一填写**，命令行传参优先于配置文件：

- **常用部署项**（取消模板注释即可生效）：`GEOCLOUD_BIND_ADDRESS`、`GEOCLOUD_HTTP_PORT`、`GEOCLOUD_WS_PORT`、`GEOCLOUD_UDP_BASE`、`GEOCLOUD_RESOLUTION`、`GEOCLOUD_FPS`、`GEOCLOUD_CONTENT_ROOT`、`GEOCLOUD_CATALOG_FILE`、`GEOCLOUD_WEB_ROOT`、`GEOCLOUD_ALLOWED_ORIGIN`（多个用逗号分隔）、`GEOCLOUD_ALLOWED_ASSET_ORIGIN`。
- `GEOCLOUD_CESIUM_ION_TOKEN`：使用 Cesium ion 影像、地形或 3D Tiles 时必填。
- **自建 TURN 中继配置**（跨公网 NAT 穿透时使用，长期共享密钥仅留在服务端）：
  - `GEOCLOUD_TURN_URLS`（如 `turn:<公网IP>:3478?transport=udp,turn:<公网IP>:3478?transport=tcp`）
  - `GEOCLOUD_TURN_SHARED_SECRET`（对应 `coturn` 的 `static-auth-secret`）
- **数据格式准备**：
  - 3D Tiles：提供 `tileset.json` 及完整子瓦片目录；本地高度偏移包装示例见 [agi-hq-offset.json](../assets/demo/agi-hq-offset.json)。
  - 矢量：通过已保存场景加载 GeoJSON（启用 GDAL 时支持 SHP、GPKG），标注字体可通过 `-FontPath` 或 `GEOCLOUD_FONT` 指定。
  - 静态模型：会话资源 `kind: "model"` 接受 `ContentRoot` 内的 `.glb` / `.gltf`，或已允许来源的 URL（下载上限 64 MiB）。浏览器不能把未校验的地址直接交给渲染进程。

### 3. 启动参数与网络端口放行

配置好 `geocloud.local.env` 后，直接执行 `.\scripts\run_geocloud.ps1` 即可；也可以在命令行显式覆盖参数：

~~~powershell
.\scripts\run_geocloud.ps1 `
  -BindAddress 0.0.0.0 `
  -ContentRoot 'D:\GeoCloudData' `
  -CatalogFile 'D:\GeoCloudData\catalog.json' `
  -AllowedOrigin 'https://app.example.com' `
  -AllowedAssetOrigin 'https://data.example.com' `
  -Resolution 720p `
  -FPS 30
~~~

服务就绪后控制台会输出 `[部署摘要]`，列出当前模式、访问地址、需放行的 TCP/UDP 端口范围、跨域来源、Cesium ion 与 TURN 状态。

- `-BindAddress`：默认 `127.0.0.1`；跨机访问需设为 `0.0.0.0`。
- `-WebRoot`：可选，用于同源托管业务前端 `dist/`；省略时纯后端启动包仅提供 `/api/*` 与 WebRTC 服务。
- `-AllowedOrigin`：允许前端页面跨域调用 `/api/*`；`-AllowedAssetOrigin`：允许服务器读取的远程资产来源（HTTP/HTTPS 协议+主机+可选端口）。
- `-Resolution` / `-FPS` / `-Codec`（`auto`/`h264`/`h265`）/ `-VideoBackend`（`auto`/`nvenc`/`amf`）：设置视频规格上限、编码协商与硬件编码后端。
- `-DesktopPreview`：打开编码前桌面预览窗口辅助排查。

**服务器防火墙与安全组默认放行端口**：
- TCP `8080`（HTTP / REST API，可用 `-HttpPort` 调整）
- TCP `18081`、`18082`（WebSocket 信令，可用 `-WsPort` / `-WsPortB` 调整）
- UDP `41000–41199`（WebRTC 媒体流，可用 `-UdpBase` 调整）

> 公网部署时请由部署侧提供 HTTPS / WSS 反向代理、访问鉴权与 Windows 后台服务常驻（如 NSSM / 任务计划程序），并配合 TURN 验证实际 WebRTC 视频连通性。

### 4. 无公网 IP 演示：Caddy 同源反代 + Cloudflare Tunnel / TURN

当本机位于家庭宽带或内网 NAT 后、希望通过单端口隧道（如 Cloudflare Tunnel）向外网演示时，需要同时打通 **同源 WSS 信令**（把 `8080` 与 `18081`/`18082` 聚合到同一本地端口并附加 `X-GeoCloud-Signaling: same-origin` 响应头）与 **TURN 媒体中继**：

1. **一次性准备**：
   - 安装 `caddy` 与 `cloudflared`（如 `scoop install caddy cloudflared`）。
   - 在 `geocloud.local.env` 中填写自建 `coturn` 中继参数（`GEOCLOUD_TURN_URLS`、`GEOCLOUD_TURN_SHARED_SECRET`）以及 Cloudflare 隧道令牌 `TUNNEL_TOKEN=`（该文件已被 `.gitignore` 排除，不会入库）。
   - 若需自定义端口，可复制 [scripts/Caddyfile.example](../scripts/Caddyfile.example) 到 `.local-deps/Caddyfile` 后修改；默认端口可直接使用模板文件。
2. **重启电脑后按顺序在 3 个终端分别启动**：

~~~powershell
# 1. 启动 GeoCloud 服务
.\scripts\run_geocloud.ps1

# 2. 启动本地同源反代（监听 127.0.0.1:8082，聚合 8080 与 /ws/18081、/ws/18082）
caddy run --config scripts/Caddyfile.example --adapter caddyfile

# 3. 启动 Cloudflare 隧道（自动读取 geocloud.local.env 中的 TUNNEL_TOKEN，指向 127.0.0.1:8082）
.\scripts\run_tunnel.ps1
~~~

---

## REST 接口

控制面路由位于 `/api`。直接加载 3D Tiles 与创建临时地球无需提前登记记录；需持久化管理时使用以下接口（或前端 `GeoCloudClient`）：

### 会话与状态
- `GET /api/engine/capabilities`：查询在线能力与容量上限。
- `GET /api/engine/status`、`GET /api/performance`：查询 worker 状态与槽位容量。
- `POST /api/sessions`：申请会话（返回 202；可传 `initialScene`、`wsPort`、`profile` 限 `720p30`/`720p60`/`1080p30`/`1080p60`）。
- `POST /api/sessions/status` / `POST /api/sessions/stop`：查询或释放会话（需传 `sessionId`、`token`）。
- `GET /api/openapi.json`：读取 OpenAPI 定义快照。

### 持久化数据集与场景
- `/api/datasets`、`/api/datasets/{id}`：支持 `GET`、`POST`、`PUT`、`DELETE`（需带 `{ revision }`）。
  - 字段：`id`（`^[A-Za-z0-9][A-Za-z0-9._-]{0,79}$`）、`kind`（`tileset`/`terrain`/`imagery`/`vector`）、`path`/`url`/`assetId`（三选一）、`name`、`credit`、`revision`。
  - `vector` 使用 `ContentRoot` 内本地文件；`tileset` 支持本地 JSON 或 HTTPS URL；`terrain`/`imagery` 使用 HTTPS URL 或正整数 `assetId`（URL 禁止携带密钥查询参数）。
- `/api/scenes`、`/api/scenes/{id}`：支持 `GET`、`POST`、`PUT`、`DELETE`。
  - 字段：`id`（保留 `empty` 不可覆盖）、`mode`（`globe`）、`camera`（可选 `{ lon, lat, rangeM }`）、`layers`（`{ id, datasetId, runtime? }`，最多 32 层；Tileset、影像、矢量可重复，地形只能有一个来源）。
- 并发控制：更新与删除必须携带当前 `revision`，修订冲突或数据集仍被场景引用时返回 `409`。

### MapGIS / 矢量导入（需 sidecar）
- `GET /api/vector-import/crs/presets`、`GET /api/vector-import/formats`：代理 sidecar 坐标系预设与可写格式。
- `POST /api/vector-import?sessionId=&token=`：`multipart/form-data` 上传（可多文件 + `prj` / `crsPresetId`），上限 100 MiB；转换后写入 `ContentRoot/_imports/`，登记临时 `vector` 数据集与场景，返回 `{ importId, sceneId, featureCount, bounds, camera, crs }`。
- `GET /api/vector-import/{importId}/export?sessionId=&token=&driver=&ext=`：下载导出 zip。
- `DELETE /api/vector-import/{importId}`：JSON `{ sessionId, token }`，删除临时场景/数据与 sidecar 缓存。

### 会话临时资源与错误码
- `POST /api/sessions/resources`（`{ sessionId, token, kind, options }`，`kind` 为 `globe` 或 `tileset`；`globe` 的 `options` 可选 `vector.path`）与 `POST /api/sessions/resources/remove`（由 SDK 自动调用）。
- 状态码：`400` 参数无效、`403` 凭据失效或未启用来源、`404` 记录不存在、`409` 修订冲突/引用占用/会话已满、`413` 请求体超过限制、`501` 未接通能力（`/api/layers`、`/api/entities`、`/api/spatial/query`）、`503` 注册表或 sidecar 不可用。
- 修改 [geocloud_api.py](../scripts/geocloud_api.py) 后更新并校验快照：`python -B scripts/generate_openapi.py` 及 `--check`。

---

## C++ 接口与扩展

面向嵌入式引擎集成，统一入口为 [geocloud/sdk.hpp](../include/geocloud/sdk.hpp)（链接 CMake target `geocloud_engine`）：
- 核心类：`Engine`（`initialize`、`start`、`stop`、`shutdown`）、`Session`、`Scene`（`load`、`loadModel`、`loadTileset`、`unload`）、`Camera`（`flyTo`、`orbit`）。
- 编译期插件（[plugin.hpp](../include/geocloud/plugin.hpp)）：通过 `GEOCLOUD_REGISTER_PLUGIN` 注册 `IPlugin` / `IDatasetProvider`（示例见 [demo_dataset_provider.cpp](../src/plugins/demo_dataset_provider.cpp)），不提供 DLL 热加载。
- 离线地理与特效模块：支持 CSV 高程网格、GDAL GeoTIFF、OGR SHP/GPKG、FreeType 标注、GeographicLib/PROJ 坐标转换及 Draco glTF；`RenderEffectsController` 目前仅做配置和预算控制，尚未在在线渲染管线中呈现对应特效。
