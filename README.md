# VMap

VMap 面向 [Map](https://github.com/MJYCo-Ltd/Map) 的地图与三维地球业务。应用通过 `Inc/` 使用地图、标绘、视点、交互和 Qt 嵌入。引擎内部使用 **Vulkan Scene Graph (VSG)**、**vsgCs** 和 **Cesium Native** 组织场景与瓦片，地理与椭球运算统一使用 **VersionMath GisMath**。

## 文档

| 文档 | 说明 |
|------|------|
| [设计文档](docs/设计文档.md) | [设计理念](docs/设计文档.md#12-设计理念)、[总体架构](docs/设计文档.md#2-总体架构)、[业务与渲染分层](docs/设计文档.md#22-业务与渲染分层强制约束)、[模型移动时的数据更新](docs/设计文档.md#23-一个模型从东侧移到西侧)、[核心设计模式](docs/设计文档.md#9-核心设计模式) |
| [使用说明](docs/使用说明.md) | [启动示例](docs/使用说明.md#32-启动示例)、[业务集成](docs/使用说明.md#5-集成入口)、[模型支持范围](docs/使用说明.md#74-模型路径) |
| [渲染验证](docs/使用说明.md#渲染验证命令) | [启动与帧率实测](docs/使用说明.md#启动与帧率实测)、[反射画面与内存实测](docs/使用说明.md#反射画面与内存实测)、[倒影缺失排查](docs/使用说明.md#117-近景倒影缺失) |

## 快速开始

1. 准备本地 vcpkg（含 VSG、Cesium Native 等）、静态 vsgCs 1.1.0 及其匹配源码、VersionMath、Qt 6.11、Vulkan SDK 和 VS 2022/2026 MSVC。构建 SceneCore 所需的 `VMAP_VSGCS_SOURCE_DIR` 见[使用说明](docs/使用说明.md)。
2. 按本机路径修改 `CMakeLists.txt` / `build-vmap.bat` 中的 `VMAP_*` 与 Qt、vcpkg 路径（或使用 CMake 缓存覆盖）。
3. 编译：

   ```bat
   build-vmap.bat
   ```

4. 在仓库 `Bin` 目录下运行（工作目录必须为 `Bin`，以便加载 `Data`、`share/vsgCs` 与依赖 DLL）：

   ```bat
   LoadMap.exe
   LoadQmlMap.exe
   ```

## 工程子目录

| 目录 | 角色 |
|------|------|
| `Inc/` | 公开业务接口与必要的通用头文件，包含 `Detail/`。两个示例只依赖该目录中的 VMap 头文件 |
| `Private/` | SceneCore、VsgExtern、ExternShape 和部分内部测试使用的实现头文件，无需随业务 SDK 分发 |
| `SceneCore/` | 核心库：业务状态、渲染匹配、Qt 窗口与渲染线程 |
| `VsgExtern/` | VSG 相关小工具与扩展 |
| `ExternShape/` | 常用外链形状（圆、弧、标注等） |
| `LoadMap/` | Qt Widgets 示例程序 |
| `LoadQmlMap/` | Qt Quick / QML 示例程序 |
| `tests/` | 业务接口检查、固定场景截图、启动和帧率测量 |
| `Bin/` | 构建输出与运行依赖（通常不提交版本库） |
| `Lib/` | MSVC 链接输出。使用 DLL 的 C++ 客户端按需链接导入库 `.lib`，`.exp` 可由链接器重新生成 |

## 设计原则摘要

- **业务接口**面向 Map 的地图与三维地球应用。`.earth` 和 `.earth.template` 文件不支持直接加载。
- **业务与渲染分层**。Widgets 和 QML 共用地图、时间、模型与视点接口。SceneCore 根据业务状态快照更新场景，管理渲染线程和设备资源。
- **算法与显示分层**。VersionMath 负责坐标转换、格网高程采样、三角网求交和简单多边形剖分。VMap 负责数据接入、版本管理、场景组织、局部渲染变换及显示。编译时需配套的 VersionMath 头文件，详见[地形接入说明](docs/使用说明.md#67-局部工程地形)。
- **[局部工程地形](docs/使用说明.md#67-局部工程地形)**支持带来源和版本的 WGS84 经纬度、米制椭球高栅格。工程查询、地表、专题覆盖与屏幕拾取共用有效范围和缺测语义。使用前请核对测量基准。
- **[库容与两期冲淤](docs/使用说明.md#68-库容与两期冲淤)** 由 VersionMath 的 Hydrology 模块计算几何库容、淤积量和冲刷量。VMap 提供工程快照、调用入口和专题显示，需另提供核准水平面积和边界掩膜。
- **地球显示**复用本地高程生成地形、海陆材质和水面掩码。仿真时间统一驱动日照、海面反光、分层体积云、云影、晨昏散射和城市夜光。
- **模型显示**保留加载器读到的原始材质和纹理。SceneCore 处理旧卫星贴图、HDR 环境光照、近景反射及地表和模型阴影。大场景按需分配反射缓冲区，移动模型可复用局部网格。详见[精确反射的存储与读取](docs/设计文档.md#精确反射的存储与读取)。

详细说明见 [docs/设计文档.md](docs/设计文档.md)。

## 许可证与仓库

代码托管于 GitHub 的 `MJYCo-Ltd/VMap`。旧版使用底层接口的工程请先阅读[接口迁移说明](docs/使用说明.md#51-加载核心库)，并重新编译依赖 VMap 的程序和插件。
