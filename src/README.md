# C++ / Win32 客户端（重构中）

当前状态：**M1–M6 完成**（**v1.8.0 测试版 / Pre-release**）—— 客户端 + HTTP.sys 服务端 + 三产物打包（`tools/package_cpp.ps1`）全部接通。
服务端含核心端点 / 搜索 / 回收站 / ZIP / 审计 / **内嵌旧版完整 Web 管理面板**，**SQLite 文件索引已接入**（`fileindex.db`，启动后台重建 + 增删改增量同步，见下文「服务端文件索引」）。
鉴权只保留 **Bearer 访问令牌**（Basic 密码已移除）；`server.json` 的 `tokens` 会生效，未配置令牌时拒绝启动。
CI：`.github/workflows/build.yml` 在 `main` 推送时触发 `cpp` job（**全部 Action 为 Node 24 版本**；
MSVC 环境由 runner 自带的 VS DevShell 初始化）：构建五变体 → 跑两套单测 → 打包 →
上传 `UsbCopy-cpp-1.8.0` artifact 并更新 GitHub Release `v1.8.0`（当前标记为 **Pre-release 测试版**，`make_latest=false`）。
旧版 .NET 的 `build` job 改为仅 `workflow_dispatch` 手动触发（不再随 main 推送自动发布）。
重构分支 `cpp-rewrite` 上的 CI 实跑记录（该分支已合并并删除）：run 53076095769（2027-01-01，3m41s，全绿）。

- 目标：C++（MSVC）+ 原生 Win32，无框架；Win10+；单文件（静态 CRT `/MT`）
- 规划：仓库上一级 `重构规划-CPP-Win32.md`
- 兼容性基线（字段/DTO/格式的唯一事实来源）：仓库上一级 `兼容性基线.md`
- 逐项对照清单：仓库上一级 `重构对照清单-CSharp-vs-CPP.md`
- 旧 C# 版本仍在 `Client/`、`Server/`，v1.7.2 为对外发布版本

## 构建

```powershell
# 首次需要工具链（本机无 Windows SDK，用 NuGet 解压包）
# 见 ..\toolchain\env.ps1 与技能 windows-msvc-toolchain-nosdk

.\build.ps1                 # 完整版    → out\bin\release\UsbCopy.exe
.\build.ps1 -Lite           # 单机版    → out\bin\release-lite\UsbCopyLite.exe
.\build.ps1 -Config debug   # 调试版（/Od /Zi + PDB）
.\build.ps1 -Tests          # M1 测试   → out\bin\release-tests\m1_tests.exe（800 项）
.\build.ps1 -Tests -Lite    # 单机版测试 → out\bin\release-tests-lite\（790 项，验 server 裁剪）
.\build.ps1 -Tests -Run     # 构建并直接跑测试
.\build.ps1 -Lite -Run      # 构建并启动
.\build.ps1 -TestDrive     # 测试专用：允许把 USBCOPY_TEST_REMOVABLE 指定的固定盘当可移动盘
.\build.ps1 -Server        # 服务端    → out\bin\release-server\UsbCopyServer.exe
```

**没有真 U 盘时怎么验证**（避免反复插拔磨损 U 盘，2027-01-01 起）：

```powershell
python tools\vhd_sim\vhd.py create            # 64MB FAT32 VHD 挂到 Z:（diskpart，需管理员）
$env:USBCOPY_TEST_REMOVABLE = "Z:\"
.\out\bin\release-testdrive\UsbCopy.exe      # 启动补扫 / 插拔事件都会认这块盘
python tools\vhd_sim\vhd.py detach            # 模拟拔盘 → 再 attach 模拟插入
```

VHD 的 `GetDriveTypeW` 是 `DRIVE_FIXED`，所以**只有** `-TestDrive` 构建才认它
（宏 `USBCopy_TEST_FIXED_DRIVE`，且必须由环境变量点名，不会误把 C:/D: 当 U 盘）。
生产构建完全不读该变量。模拟盘替代不了的两件事：真实 U 盘的 FAT mtime 粒度、硬件级拔盘。

测试程序支持只读探针模式（跨语言比对用）：

```powershell
.\out\bin\release-tests\m1_tests.exe --import-xml <settings.xml>   # 导入并打印全部字段
```

编译选项固定为 `/std:c++20 /permissive- /W4 /WX /utf-8 /EHsc /MT /GR-`：
**`/WX` 意味着任何警告都会让构建失败**，这是硬门槛，不要为了编过去而加 `/wd`。

要求：MSVC 14.4x+、Windows SDK 10.0.26100+（NuGet 包即可）、`toolchain\env.ps1` 可定位到二者。

## 运行参数

| 参数 | 说明 |
|---|---|
| `--tab=N` | 启动时直接切到第 N 个页签（0=主界面，1=高级，2=服务器配置[仅完整版]，3=关于），便于截图与调试 |
| 无参数 | 正常启动 |

## 结构

```
src/
  common/
    win_util.h/.cpp      Scale/DpiOf/CreateUiFont/SetFontForChildren/UTF-8 转换/HandleGuard
    path_util.h/.cpp     归一化、.. 拒绝、目录边界（OrdinalIgnoreCase）、\\?\ 长路径、reparse point
    json.h/.cpp          极简 JSON（int64 保真、键保序、深度 64）
    xml_lite.h/.cpp      只解析 XmlSerializer 输出子集（settings.xml 导入用）
    settings.h/.cpp      AppSettings（43+11 字段）、两级路径、原子写、DPAPI、导入、损坏备份、加载门禁
    log.h/.cpp           [HH:mm:ss] 行格式、三开关、900 行、5MB 轮转、线程安全
    copy_options.h       25 个 CopyOptions 字段 + DuplicateAction/DecisionKind/reason::
    file_filter.h/.cpp   判定顺序、通配符走 FindFirstFileExW、盘级标记 DetectDriveAction
    name_util.h/.cpp     目录名清洗（1:1）+ BuildDriveFolderName（D34：序列号不许被截）
    copy_callbacks.h/.cpp CopyCallbacks 四回调 + Counters（D30：每个最终决策立即上报）
  client/
    app/
      main.cpp           WinMain、单实例、COM、通用控件初始化、--tab / --hidden 解析
      MainWindow.h/.cpp  窗口、页签、页容器、控件工厂、布局、托盘；控件 ID 枚举
      MainWindow.Backend.cpp  设置流 / 复制编排 / 监听接线 / 热键 / 托盘通知（M3）
      settings_bridge.h/.cpp  AppSettings → CopyOptions（GUI 与 --headless 同源）
      hotkeys.h/.cpp     全局热键：U→S→B 唤回、3 秒内 5×ESC 退出
      headless.h/.cpp    --headless 控制台入口（JSONL 输出，验收用）
      copy_engine.h/.cpp 复制引擎（遍历 / CopyFileExW / 冲突策略 / 去重 / 限速 / 目录树）
      usb_watcher.h/.cpp 设备通知 + 盘级串行队列
      ui_settings.h      早期界面的状态模型（仅布局参考，持久化已走 settings::AppSettings）
    res/
      app.rc             图标 + 清单 + 版本信息
      app.manifest       ComCtl v6 / PerMonitorV2 / longPathAware / asInvoker
      icon.ico
  tests/
    m1_tests.cpp          M1 验收测试（控制台，退出码 0 = 全绿；`--import-xml` 为探针模式）
  server/
    main.cpp              HTTP.sys 服务端（端点/鉴权/回收站/ZIP/审计/Web 首页；端点清单见文件头）
    file_index.h/.cpp     SQLite 文件索引（Win10+ 自带 winsqlite3.dll）：启动后台重建 + 增量同步
    web_assets.h/.cpp     内嵌旧版 Web 管理面板（由 Server/wwwroot 的 index.html/style.css/app.js 原样生成）
build.ps1                 编译 + 资源 + 链接（不依赖 CMake / nmake）
tools/
  interop/
    verify_dpapi_settings.py  跨语言验证：Python 独立 DPAPI → C# 真实加解密 → C++ 导入
    README.md                 为什么它必须入库、怎么跑、退出码含义
  CopyHarness/                C# CopyEngine 的 headless 运行器（M2 验收基准）
```

> `tools/` 下的 Python 脚本是**开发期工具**，不参与构建、不进发行包。
> 「不引入第三方文件」这条约束针对**运行时/部署**（单 exe、无随附 DLL、无第三方库），
> 不限制开发工具。

## 关键实现说明

- **页容器**：`UsbCopyPageHost` 子窗口覆盖页签显示区，所有页内控件都挂在它下面。
  原因：主题下 TabCtrl 页体是 `#F9F9F9`，而按钮/复选框按 `COLOR_BTNFACE (#F0F0F0)` 绘制，
  直接挂在主窗口上会出现一块块灰底；用容器统一背景色后消失，同时为后续滚动做了准备。
- **控件通知**：页容器的 `WM_COMMAND` 统一转发给主窗口处理。
- **DPI**：清单声明 PerMonitorV2；控件尺寸全部按 96dpi 设计值经 `MulDiv` 缩放；
  `WM_DPICHANGED` 里重建字体并重新布局。
- **字体**：`Microsoft YaHei UI` 9pt（标题用 semibold），ClearType。
- **单文件**：`/MT` 静态 CRT；图标/清单/版本信息编译进 exe；运行只依赖系统 DLL。
- **固定窗口尺寸**：960×590 客户区（`WM_GETMINMAXINFO` 锁定），避免控件在缩放时错位；
  日志区自带滚动条。
- **配置路径**：与 C# 一样两级 —— 已存在的 `exe\settings.json` → 已存在的
  `%APPDATA%\UsbCopy\settings.json` → exe 目录可写则用 exe 目录 → 否则用 `%APPDATA%`
  （两级都不可写时**保存会失败并报错**，不静默兜底）。
  单机版用 `settings.lite.json`，与完整版**永不共享**配置文件（避免单机版重置掉服务器配置）。
- **损坏配置**：解析失败时先把文件改名 `settings.json.corrupt`（重名加时间戳）再回退默认值，
  避免下一次保存把用户 43 个字段永久覆盖。
- **目录命名**（M2 的关键不变量）：`{卷标或盘符}_{卷序列号}`，正向建目录与反向找目录
  必须走同一个 `BuildDriveFolderName`。C# 的 `SanitizeFolderName` 把 `"前 45 + ~"` 作用在
  **拼好的整体**上，长卷标会把序列号一起截掉（→ 反向复制永远找不到目录），
  所以这里**先按预算截断卷标（8 位序列号时上限 40），再拼完整序列号**（基线偏差 D34）。
- **模式匹配必须去重**（D37）：Word 组的 `*.doc` 在 Windows 上会通过 8.3 短名匹配 `a.docx`，
  C# 是嵌套 `foreach` 且无文件级去重 → 实测 `KeepBoth` 下每个 `.docx` 变两份。
  引擎必须用 `file_filter::CollectMatchedNames` 在**目录内取并集**，不要写嵌套 for。
- **取消单独成一个 action**（D38）：C# 把 `OperationCanceledException` 吞成 `fail`，
  C++ 输出 `action=cancel` + `skipReason=cancelled`（计数仍算 failure，与 C# 数字一致）。
- **服务端 Web 面板**：`GET /`、`/css/style.css`、`/js/app.js` 直接返回内嵌的旧版 `Server/wwwroot` 资源（免认证），
  行为对齐旧 .NET 服务端：`list` 返回 `{total,page,pageSize,items:[{path,name,sizeBytes,lastWriteTimeUtc,isDirectory}]}`
  （目录项 path 带尾 `/`、目录在前按名排序；`recursive=true` 只列文件；分页 `page/pageSize≤1000`）；
  `stats` 补 `availableDiskMB/totalDiskMB/pendingChunks`；`POST /api/file/cleanup` 实际清理过期分块并返回 `cleanedChunks`；
  `POST /api/file/download-zip` 接收 `{paths:[...]}`（store 模式，最多 200 项 / 1GB，条目名过滤 `..`）；
  回收站列表返回 `.trash/<路径>` 与 `sizeBytes/lastWriteTimeUtc`，`restore` 接受 `.trash/` 前缀。
  控制台输出：控制台用 `WriteConsoleW`（解决中文变 `????`），重定向时写 UTF-8。
- **DPAPI**：`CryptProtectData(CurrentUser)` + 固定 entropy（`U盘文件复制器_SALT_2024` 的 UTF-8，
  29 字节），密文以 **Base64** 存盘，与 C# 版可互相解密。
  改这块后必须跑 `tools\interop\verify_dpapi_settings.py`（让 C# 版真实参与一次加解密）。
- **服务端文件索引（SQLite）**：`<root>\fileindex.db`，表结构与旧 .NET 版 `Server/Services/FileIndex.cs`
  一致（`files(path PK, name, size, last_write, is_dir)`；`path` 相对根、`'/'` 分隔，
  `last_write` 为 ISO 8601 UTC 的 `"O"` 形态，`is_dir` 恒 0 —— 只索引文件，与 C# 相同）。
  - **不引入第三方文件**：链接的 `winsqlite3.lib` 指向 **Windows 10+ 自带的 `winsqlite3.dll`**
    （系统 DLL，不随包分发），服务端仍是单 exe；其余构建不链接它。
  - **启动**：打开库后在**后台线程**全量重建（`DELETE FROM files` + 事务内批量写入）。
    重建完成前 `FileIndex::Ready()==false` → `search`/`stats` 回退实时扫描，口径一致；
    重建失败也保持回退（不会因为索引坏了导致接口不可用）。
  - **增量同步**（与文件操作同一请求内完成）：`PUT /api/file/file`、`POST /api/file/merge`、
    `POST /api/file/restore` → `UpsertFromDisk`；`DELETE /api/file/file`（软删与回收站内硬删）
    → `Remove`。`.trash` 不进索引；分块/回收站/保留文件名的排除集中在 `IsExcludedEntryName`。
  - **搜索**（`GET /api/file/search`）：支持 `keyword` / `extension` / `startDate` / `endDate` /
    `page` / `pageSize`，走索引（`name LIKE` 过滤，`ORDER BY last_write DESC`，与 C# 相同）；
    **响应对齐旧 .NET 服务端**：`{ total, page, pageSize, items:[{path,name,sizeBytes,sizeKB,
    sizeMB,lastWriteTimeUtc,isDirectory}] }`（`lastWriteTimeUtc` 为 `yyyy-MM-ddTHH:mm:ssZ`）。
  - **统计**（`GET /api/file/stats`）：走索引 `COUNT(*)/SUM(size)`（递归、排除保留项），
    返回原有 `fileCount`/`totalBytes`/`rootPath`，并补旧服务端的 `totalFiles`/`totalSizeBytes`/`totalSizeMB`。
  - **已知限制**：服务运行期间**绕过 API 直接往 root 里放/删文件**不会被感知（与 C# 相同，
    重启时重建即可）；如需索引不可用时的行为见 `fileindex.db` 被占用/损坏 → 自动回退扫描。

## 已完成 / 未完成

| 项 | 状态 |
|---|---|
| 复制引擎（过滤/去重/限速/目录树/反向复制） | ✅ M2 |
| U 盘监听（`RegisterDeviceNotification`）+ 启动补扫 + 盘级串行队列 | ✅ M2 |
| 无 UI 的 `--headless` 模式（便于自动化验证） | ✅ M2 |
| 配置 UI 接线（600ms 防抖、「保存设置」、日志路径跟随目标） | ✅ M3 |
| 托盘热键（U→S→B、5×ESC）、开机自启（含隐藏启动） | ✅ M3 |
| 立即复制 / 取消复制 / 插入即复制 / 完成通知 | ✅ M3 |
| 服务器上传（WinHTTP）+ 远程浏览 | ✅ M4 |
| 服务端（HTTP.sys；含 SQLite 索引、回收站、ZIP、审计、Web 首页） | ✅ M5 |
| 双版本客户端 + 服务端 + 单机版三产物打包 / CI `cpp` job | ✅ M6（`tools/package_cpp.ps1`、`.github/workflows/build.yml`） |

> **新增模块别忘 build.ps1**：`$commonSources` 里的源文件按**文件名**生成 obj，
> 新增文件要同时加到「客户端」与「测试」两个列表（测试链接 `copy_engine` /
> `settings_bridge` / `hotkeys` / `usb_watcher`，不链接 `MainWindow.cpp`）。
