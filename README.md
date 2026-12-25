# VMap

VMap 是面向 [Map](https://github.com/MJYCo-Ltd/Map) 同源业务能力的三维数字地球与地图可视化引擎实现，对外头文件与接口形态与 Map 保持一致，底层渲染由 **Vulkan Scene Graph (VSG)**、**vsgCs**、**Cesium Native** 组织场景与瓦片，地理与椭球运算统一走 **VersionMath GisMath**。

## 文档

| 文档 | 说明 |
|------|------|
| [docs/设计文档.md](docs/设计文档.md) | 架构、模块划分、业务/渲染分层、匹配规则与依赖 |
| [docs/使用说明.md](docs/使用说明.md) | 环境、编译运行、目录约定、接口用法与能力边界 |

## 快速开始

1. 准备依赖：本地 vcpkg（含 VSG、Cesium Native 等）、vsgCs 安装目录、VersionMath、Qt 6.11、Vulkan SDK、VS 2022/2026 MSVC。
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
| `Inc/` | 对外公开头文件（与 Map 对齐的 Plot / SceneGraph / Hud 等接口） |
| `SceneCore/` | 核心库：业务状态、渲染匹配、Qt 窗口与渲染线程 |
| `VsgExtern/` | VSG 相关小工具与扩展 |
| `ExternShape/` | 常用外链形状（圆、弧、标注等） |
| `LoadMap/` | Qt Widgets 示例程序 |
| `LoadQmlMap/` | Qt Quick / QML 示例程序 |
| `Bin/` | 构建输出与运行依赖（通常不提交版本库） |

## 设计原则摘要

- **功能对齐 Map，不追求完整 osgEarth `.earth` 生态**；`.earth` / `.earth.template` 路径直接拒绝。
- **运算一套**：坐标、椭球、求交等一律 VersionMath；显示组织用 Cesium Native + vsgCs + VSG。
- **业务与渲染解耦**：业务只维护状态并 `RequestRender()`；渲染线程按快照规则匹配 VSG 场景图。
- **材质**：标绘与辅助几何默认 PBR（vsgCs / VSG Builder），不复刻旧 OSG 固定管线着色器。

详细说明见 [docs/设计文档.md](docs/设计文档.md)。

## 许可证与仓库

代码托管于 GitHub：`MJYCo-Ltd/VMap`。对外接口命名与 Map 保持一致，便于业务侧切换或并行验证。