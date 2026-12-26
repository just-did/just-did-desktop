# 刚刚做了什么 · Just Did（电脑端）

「刚刚做了什么」日报系统的**电脑端**，是整个系统的**唯一权威数据源**。它在本机记录日常事务、通过局域网 HTTP 服务接收手机端提交的数据，并全量存储所有日报内容。配合手机端 App 使用：电脑端启动服务后，手机扫码即可接入提交。

## 版本更新

- **桌面端 v1.2.7**：新增本地日报全文搜索（中英文分词、按日匹配、高亮摘要和相关度 Top30）；独立可重建索引不改变现有日报、同步和迁移格式。[完整版本说明](docs/releases/v1.2.7.md)
- **桌面端 v1.2.6**：迁移状态、回执与独占锁统一到配置数据根内部；已完成的数据根可整体搬迁并保留历史，正常使用不再要求父目录可写。旧版已完成历史安全归位，异常数据与历史冲突仍保守阻断，日常同步与 Android v1.2.3 协议不变。[完整更新说明](docs/releases/v1.2.6.md)
- **桌面端 v1.2.5**：扫码迁移与备份导入改为预览后确认合并，完成后恢复配置数据根并加强异常恢复、旧版归位与启动安全保护；日常同步改用 Qt Network + MIT llhttp，保持 Android v1.2.3 协议兼容，补齐发行许可告示及对应源码资产。[完整更新说明](docs/releases/v1.2.5.md)

## 功能特性

- **悬浮输入窗**：屏幕右侧始终置顶的快捷记录窗口，未激活时缩起、单击展开输入、双击唤起主窗口
- **完整管理界面**：日历视图（有记录的日期带绿点）+ 时间线查看 + 存储统计与管理（按周/月/年阈值批量清理，带确认门槛）
- **日报搜索**：主窗口输入关键词，按相关度显示最多 30 个匹配日期并高亮单行摘要；点击日期打开正式日报。首次使用、批量同步及迁移/备份导入后可手动更新待处理索引。[详细设计与边界](docs/issue-22-diary-search.md)
- **扫码连接**：主界面显示局域网二维码，手机端扫码即可获取服务地址
- **HTTP 同步服务**：4 个 REST 接口（存活探测 / 提交 / 拉取 / 索引拉取），支持手机端数据互通
- **两阶段同步**：提交先「暂存」再「覆盖」，任一步失败可断点续跑；按批 ID 幂等，重复提交直接返回成功
- **启动自动恢复**：中断的同步批次在下次启动时自动完成覆盖并刷新界面
- **本地隐私**：所有日报数据仅存本机文件与本地 SQLite 索引，绝不出网
- **应用访问保护**：可选开启应用密码、Windows Hello 系统验证、手动锁定、空闲锁定和 Windows 锁屏联动；主窗/悬浮窗共享状态，已有手机同步继续工作。本功能不加密日报或限制直接文件访问。[使用说明与边界](docs/issue-12-app-access.md)
- **一键便携打包**：PowerShell 脚本自动完成编译 → Qt 运行库部署 → 压缩，产出解压即用的便携 zip

## 架构

```
┌──────────────────────────────────────────┐
│              电脑端（主端）               │
│                                          │
│  ┌──────────┐  ┌──────────────────┐     │
│  │ 悬浮输入窗 │  │   完整管理界面     │     │
│  │ (仅记录)  │  │  (日报查看+管理)   │     │
│  └────┬─────┘  └────────┬─────────┘     │
│       │                 │                │
│       └────────┬────────┘                │
│                ▼                         │
│  ┌──────────────────────────┐           │
│  │       本地存储             │           │
│  │  just-did-data/ (数据根)  │           │
│  │    data/YYYY/MM/DD.txt   │           │
│  │    just_do.db (索引)      │           │
│  └────────────┬─────────────┘           │
│               │                          │
│  ┌────────────┴─────────────┐           │
│  │       HTTP 服务端         │           │
│  │  GET  /health            │◄── 手机端  │
│  │  POST /sync/submit       │◄── 手机端  │
│  │  POST /sync/fetch        │──► 手机端  │
│  │  POST /sync/fetch-index  │──► 手机端  │
│  └──────────────────────────┘           │
└──────────────────────────────────────────┘
```

代码按四层静态库组织，依赖方向为 `justdid_ui → justdid_service → justdid_core → justdid_common`：

| 层 | 目录 | 职责 |
|------|------|------|
| UI | `src/ui/` | QML 界面、ViewModels/Models、二维码生成 |
| 服务 | `src/service/` | HTTP 服务、同步状态机、日报查询/清理封装 |
| 核心 | `src/core/` | 配置、日志、SQLite、文件读写、业务逻辑 |
| 公共 | `src/common/` | 纯头文件：数据结构、错误码、常量 |

## 技术栈

| 组件 | 用途 |
|------|------|
| C++17 | 主语言 |
| Qt 6.8.3（Core / Quick / Network / Sql） | UI + 网络 + SQLite + HTTP 服务 |
| CMake 3.20+ | 构建 |
| SQLite | 日历索引与同步批次状态 |
| yaml-cpp | 配置文件解析 |
| minizip-ng | ZIP 解压（同步提交解析） |
| PowerShell | 一键打包脚本 |

## 构建

### 前置条件

- Windows 10/11
- Visual Studio 2022（含「使用 C++ 的桌面开发」工作负载）
- Qt 6.8.3 `msvc2022_64` 套件（Qt Network、Qt Quick、Qt SQL 等；不需安装 Qt HTTP Server 或 Qt WebSockets）
- CMake 3.20+

yaml-cpp 与 minizip-ng 由 CMake FetchContent 自动拉取，无需手动安装，但**首次配置需要联网**。

### 配置与编译

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH="C:/Qt/6.8.0/msvc2022_64"
cmake --build build --config Release
```

`-DCMAKE_PREFIX_PATH` 请指向**你自己的** Qt msvc2022_64 安装目录（上面是示例值；路径含空格时务必加引号）。产物为 `build/src/Release/JustDid.exe`。

> 若 `cmake` 不在 PATH 中，用完整路径调用即可，例如
> `"C:/Program Files/CMake/bin/cmake.exe" -B build -S . -DCMAKE_PREFIX_PATH=...`。

### 运行

任选其一：

1. 用 Qt 自带的 `windeployqt` 把 Qt 运行库部署到 exe 所在目录（见下方打包脚本，或手动执行）；
2. 把 Qt 的 `bin` 目录加入 PATH 后直接运行 exe。

### 常见问题

- **修改 CMakeLists.txt 后重新配置静默失败**（只打印一行就退出）：删除 `build/CMakeCache.txt` 与 `build/CMakeFiles` 后重新配置即可（部分缓存会导致增量配置失败）。
- **不要整目录删除 `build/`**：其中包含 windeployqt 部署的 Qt DLL（不在 CMake 构建清单里），推平后需重新部署 DLL 才能运行。

## 打包发布

### 本地 Windows x64 绿色包

原命令不变，在仓库根目录执行：

```powershell
powershell -ExecutionPolicy Bypass -File scripts/package.ps1
```

脚本会配置并构建 Release，再用 **同一套 Qt** 的 `windeployqt` 部署 Qt DLL、QML、Windows 平台和 SQLite 插件。以前需要先编译出 `JustDid.exe`；现在首次直接运行打包脚本即可。默认使用独立的 `build/portable/`，不覆盖原 `build/src/Release/`。打包需 CMake 3.21+（Visual Studio 2022 生成器）、MSVC x64 运行库和 Qt 套件；首次配置仍需联网下载 CMake 依赖。

- 默认输出 `dist/JustDid_v<版本>_portable.zip` 与匹配的 `dist/JustDid_v<版本>_corresponding-source.zip`。运行应用只需解压完整便携 ZIP 后双击 `JustDid.exe`，不要只复制 EXE；源码 ZIP 单独提供许可证、对应源码和可替换/重链接说明。脚本只清理本次创建的暂存目录，不覆盖已有解压目录或已发行的资产。便携包不含本机配置、日志、日报、数据库或开发产物。
- 默认取 `CMakeLists.txt` 的版本，原有 `-Version` 参数仍保留，可覆盖**本地产物文件名**，不会改 EXE 的内嵌版本。正式发布时同步更新 `CMakeLists.txt` 和 `src/app.rc` 的版本，并在 `docs/releases/v<版本>.md` 保存对应更新说明。
- 加 `-RunTests` 在打包前运行 CTest。可用 `-QtRoot` 指定 Qt 套件根目录、用 `-BuildDir` 和 `-DistDir` 指定构建和输出目录；现有的 `JUSTDID_CMAKE` 和 `JUSTDID_WINDEPLOYQT` 环境变量仍支持。重复打包会复用匹配的构建缓存；若更换 Qt、VS 套件或缓存不匹配，用新的 `-BuildDir`，脚本不会删除已有构建目录。示例：

```powershell
powershell -ExecutionPolicy Bypass -File scripts/package.ps1 -RunTests -QtRoot D:/Qt/6.8.3/msvc2022_64
```

### GitHub Actions

| 触发方式 | 构建的代码 | 下载位置 |
| --- | --- | --- |
| 在 **Windows portable release** 工作流点 **Run workflow** | 远端 `main` 在检出时的最新提交，与触发页面所选分支无关 | 该次运行的 **Artifacts**，便携 ZIP 文件名带短提交号，含匹配对应源码 ZIP 及各自 SHA-256；不会创建 Release |
| 推送新正式版本标签（如 `v1.1.2`） | 标签指向的提交 | 测试通过后创建同名 **GitHub Release 草稿**（验收后手动公开），附便携 ZIP、对应源码 ZIP 及各自 SHA-256 校验文件 |

先把工作流合入 `main`；打正式标签前确认对应提交已包含工作流。标签的版本号必须与 CMake 和 EXE 资源版本一致。不要移动旧标签或用重跑覆盖已发布的资产。当前生成绿色便携 ZIP 与独立对应源码 ZIP，不生成安装包。

工作流会在另一台没有安装 Qt 套件的 Windows Runner 上解压并检查应用能否启动。首次公开发布前，仍建议把 ZIP 拷到没装 Qt、Visual Studio 的 Windows 10/11，解压运行，新增一条测试记录、退出再打开核对记录。不要用自己的日报目录做该验收。

**正式分发前**：流水线校验实际组件、许可告示和 Qt LGPL 精确对应源码资产，发行包需同时提供源码 ZIP 及校验值。Mesa/LLVM 保留官方软件渲染器，校验 Qt 官方预编译档、二进制 SHA、归属及原始许可；未取得的 Qt 修改版构建配方如实披露，上游参考源码不冒充该修改版。`-LocalAuditOnly` 仅用于本地测试，禁止对外发行。详见 [发行许可、源码和可替换说明](docs/issue15-license.md)。

## HTTP API

4 个 REST 接口均通过局域网访问（服务启动后主界面显示二维码，手机端扫码获取地址）：

| 接口 | 方法 | 说明 |
|------|------|------|
| `/health` | GET | 存活探测，手机端每 60s 调一次，无状态副作用 |
| `/sync/submit` | POST | 接收手机端 ZIP 批数据，两阶段合并入本地日报文件 |
| `/sync/fetch` | POST | 按日期列表/范围返回日报内容 ZIP |
| `/sync/fetch-index` | POST | 按日期列表/范围返回索引条目（仅路径与大小，不含内容） |

错误码：

| 码 | 含义 |
|----|------|
| `0` | 成功（含幂等重复提交） |
| `1` | 存储错误（500）或请求日期均无数据（404） |
| `-1` | 内部错误（500） |
| `-2` | 请求超限（400） |
| `-3` | 参数无效（400） |
| `-5` | 同步处理中（429） |

（`-4` 版本冲突已废弃。）

要点：

- **幂等与断点续跑**：提交携带 `X-Batch-ID` 请求头，服务端以批 ID 为主键记录状态；「已完成」的重复请求直接返回成功；中断的批次下次同 ID 请求断点续跑
- **拉取限制**：日期列表 ≤32 个，或区间跨度 ≤31 天
- **同步互斥**：同一时刻至多一个同步处理，锁占用时返回 `-5`

## 数据存储

```
{应用根目录}/
  just-did-data/           # 用户数据根（默认名，config.yml 的 data-root 可配置为任意路径）
    data/
      {YYYY}/{MM}/{DD}.txt # 日报内容，UTF-8
    just_do.db             # SQLite 索引
    .justdid.lock          # 运行期间的数据根独占锁
    .justdid/              # 迁移状态、回执及任务暂存
      search/index.sqlite # 可重建的本地全文索引与待更新队列
  logs/
    just-did.log           # 运行日志（4MB 滚动）
  config.yml               # 配置文件（端口、窗口位置、data-root 等）
```

- 数据根 `data-root` 配置：默认 `{应用目录}/just-did-data`，可指向任意目录（相对路径按应用目录解析、绝对路径原样）；db 与日报同根管理
- 迁移管理文件位于数据根内。已完成且退出应用后可整体搬迁数据根并保留历史；运行或迁移过程中不要删管理目录/锁。新旧版本不可并发使用同一数据根，详见 [Issue #20 数据根管理文件](docs/issue-20-root-management-files.md)。
- 日报文件格式：`HH:MM` 开头的时间块，块内多条记录直接换行，块间空行分隔；记录按时间递增排序
- SQLite 仅存索引：日历索引表（日期、路径、大小、乐观锁版本）与同步批次表（批 ID、受影响日期、状态）；**日历视图只查索引，点击具体日期才读文件**，内容与索引分离
- 全文索引位于 `.justdid/search/`，包含可重建的日报正文副本和词元，不是第二权威数据源，不随迁移/备份 ZIP 发送。首次更新或批量收集后通过主窗口“更新索引”处理待更新日期；退出应用后如需降级，应先备份完整数据根，并确认无未完成任务，再将该独立搜索子目录移至外部备份位置。不要删除整个 `.justdid/`。
- **隐私声明：所有数据只保存在你自己的电脑上**，应用不包含任何数据上传逻辑

## 许可证

本项目以 [Apache License 2.0](LICENSE) 开源，版权归 zhouyp001 所有。应用图标为作者自制。

本项目使用以下第三方组件，其版权归各自所有者：

| 组件 | 许可证 |
|------|--------|
| Qt 6.8.3 基础模块（Qt Network/Quick/SQL/SVG 等） | LGPL-3.0 选项；实际文件、SBOM 和对应源码见发行资产 |
| llhttp 9.5.0 | MIT；替换 Qt HTTP Server 作为 HTTP 解析器 |
| CppJieba 5.6.7 / limonp 1.0.2 | MIT（固定源码、随附词典/模型、许可和已知来源边界见对应源码 ZIP） |
| yaml-cpp | MIT |
| minizip-ng（含 zlib） | zlib License |
| qrcodegen（Project Nayuki） | MIT |
| Mesa llvmpipe 11.2.2 / LLVM 3.6.2 | MIT / Boost / NCSA 等（官方归属、原始许可和上游参考源码随包；Qt 修改版配方未取得） |
| Microsoft VC Runtime / D3DCompiler | Microsoft 再分发条款（非开源） |

## 致谢

- [Project Nayuki](https://www.nayuki.io/) 的 QR Code 生成库
- [yaml-cpp](https://github.com/jbeder/yaml-cpp)、[minizip-ng](https://github.com/zlib-ng/minizip-ng)、Qt 项目
