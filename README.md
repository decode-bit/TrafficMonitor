**简体中文 | [English](./README_en-us.md)**

# TrafficMonitor · Win11 任务栏零重叠修复版（社区维护 Fork）

> 本仓库 Fork 自原作者 [zhongyang219/TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor)，专门修复 **Windows 11（特别是 Build 26100 / 26200 / 26300 及以上新版本）开启「显示任务栏窗口」后，与系统任务栏按钮重叠** 的问题。下方完整保留了原作者的项目介绍。

[![GitHub release](https://img.shields.io/github/v/release/decode-bit/TrafficMonitor?label=%E4%BF%AE%E5%A4%8D%E7%89%88%20Release&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/releases/tag/v1.86-avoid)
[![Build Avoid](https://img.shields.io/github/actions/workflow/status/decode-bit/TrafficMonitor/build-avoid.yml?branch=master&label=%E4%BA%91%E7%AB%AF%E7%BC%96%E8%AF%91&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/actions/workflows/build-avoid.yml)

## 效果预览（实机实拍，非拼接图）

测试环境：Windows 11 Build 26300.9974，3840×2160（200% 缩放）。

![修复后任务栏局部效果：应用按钮完整显示、TrafficMonitor 完整槽位、磨砂背景连续](Screenshots/Win11_Slot_Reserve_Preview.png)

<details>
<summary>点击查看全宽 3840px 任务栏实拍</summary>

![修复后全宽任务栏实拍](Screenshots/Win11_Slot_Reserve_Full.png)

</details>

副屏未开启任务栏窗口时（无 TM 屏）同样保持保护：按钮在副屏正中心原生居中，`Clash Verge` 等短中标签完整显示全词，右端绝不越过时钟与托盘前 12px 安全线，切屏瞬间也不失守：

![副屏无 TM 时正中心居中且绝不压时钟日期](Screenshots/Win11_Slot_Reserve_Secondary.png)

## 与官方原版对比

| 对比项 | 官方原版 v1.86 | 本 Fork 修复版 |
| --- | --- | --- |
| 新版 Win11（Build 26xxx）系统识别 | `FindWindowExW` 找不到新版任务栏组件时**误判为 Win10**，走错经典任务栏逻辑导致错位重叠 | 增加子窗口遍历兜底识别，**正确进入 Win11 分支** |
| 开启「显示任务栏窗口」后 | 压在 QQ、Clash、浏览器等任务栏按钮上 | TM 固定在通知区左侧专属槽位，按钮排布上限圈定在安全红线内，**零重叠**；未占满时按钮位置完全不动 |
| TrafficMonitor 显示内容 | 被按钮遮挡 | **完整显示**（不精简、不隐藏任何监测项） |
| 任务栏磨砂背景 | 压盖或剪短背景导致右侧露出壁纸断层 | **全宽连续无断层**（不压外层任务栏背景控件） |
| 其他任务栏按钮位置与宽度（未占满时） | 被覆盖遮挡 | **与退出 TM 时完全一致**（实测每个按钮 `ΔX=0、ΔW=0`）：原生居中、原生全词宽，TM 就像不存在一样 |
| 任务栏占满时的排布 | 按钮直接伸进 TM 底下重叠 | 仅在按钮群即将越过 TM 左侧安全线时，才由 Windows 原生紧凑规则压缩宽度避让；关窗减少后由系统原生动画一次性恢复 |
| 系统任务栏合并设置（`TaskbarGlomLevel`） | — | **完全不修改** |
| 退出 / 异常崩溃后 | — | **1~2 秒内自动清除全部修改**，任务栏按钮恢复原样；重启软件自动恢复预留 |
| Direct2D 渲染下自定义字体 | 名称带字重后缀的字体（如 `OPPO Sans 4.0 Medium`）被当作家族名传给 DirectWrite，找不到家族后静默回退成默认微软雅黑 | **修复字体解析**：先校验是否为有效 DirectWrite 家族名；不是则经官方 GDI 互操作接口解析出真实家族名与字重（Medium→500、SemiBold→600 等），D2D 与 GDI 字形一致；普通字体行为不变 |

## 下载与安装

前往本 Fork 的专属 Release 页面下载（**请勿下载上方原版链接中的官方包**，原版包不含此修复）：

👉 **https://github.com/decode-bit/TrafficMonitor/releases/tag/v1.86-avoid**

- **Standard x64（标准版，支持温度监控）**：[`TrafficMonitor-V1.86-Avoid-Standard-x64.zip`](https://github.com/decode-bit/TrafficMonitor/releases/download/v1.86-avoid/TrafficMonitor-V1.86-Avoid-Standard-x64.zip)（需要管理员权限运行）
- **Lite x64（Lite 版，无温度监控）**：[`TrafficMonitor-V1.86-Avoid-Lite-x64.zip`](https://github.com/decode-bit/TrafficMonitor/releases/download/v1.86-avoid/TrafficMonitor-V1.86-Avoid-Lite-x64.zip)

### 安装步骤

1. **全新使用**：解压 zip 到任意文件夹，**确保 `TMTaskbarReserve.dll` 与 `TrafficMonitor.exe` 始终在同一个目录**，然后运行 `TrafficMonitor.exe`，在设置中正常勾选「显示任务栏窗口」即可。
2. **覆盖已有安装**：先**完全退出**正在运行的旧版 TrafficMonitor（右键托盘图标 → 退出），再把压缩包内的 `TrafficMonitor.exe` 和 `TMTaskbarReserve.dll` 复制进去覆盖（保留你原有的 `config.ini`、皮肤、`language` 文件夹及硬件监控库不动），重新启动即可。
   - **重要提示（DLL 被 explorer 锁定）**：只要之前运行过本 Fork 并启用了任务栏槽位预留，`TMTaskbarReserve.dll` 就会加载进 `explorer.exe` 并常驻（模块不提供运行中自卸载），直接复制同名文件可能提示「文件正在使用」。覆盖升级前请先**重启一次资源管理器**（在任务管理器中找到「Windows 资源管理器」→ 右键「重新启动」），或将旧 `TMTaskbarReserve.dll` 改名移走后再拷入新版，然后启动新版 TrafficMonitor 即可。
3. 本功能**默认自动开启**，无需修改系统设置。

### 如何临时关闭区域预留？

如需恢复纯原版行为，关闭 TrafficMonitor 后，打开 `config.ini` 在 `[config]` 段添加或修改：

```ini
[config]
win11_slot_reserve = 0
```

保存后重新启动 TrafficMonitor 即可（`1`/`true` 为默认开启，`0`/`false` 为关闭）。

该开关已接入程序原生 `LoadConfig` / `SaveConfig` 配置读写路径：便携模式读写 exe 同目录的 `config.ini`，非便携（AppData）模式自动读写 `%APPDATA%\TrafficMonitor\config.ini`，不会串路径。注意请在 **退出 TM 后** 修改配置文件，以免退出时 `SaveConfig` 将内存中的当前值写回覆盖。

## 技术原理（供开发者与开源社区参考）

本方案由两部分组成，代码均在本仓库内完全公开：

1. **Win11 任务栏识别兜底（`TrafficMonitor/TrafficMonitor.cpp`）**
   在新版 Windows 11（实测 Build 26300.9974）中，`Windows.UI.Composition.DesktopWindowContentBridge` 窗口真实存在于 `Shell_TrayWnd` 的子窗口列表中，但 Win32 `FindWindowExW` / `FindWindowW` 按类名查找会持续返回空句柄。官方原版 `CheckWindows11Taskbar()` 仅依赖该接口判断，导致 100% 误判为 Win10 并创建 `CClassicalTaskbarDlg` 去移动经典任务栏部件。本修复在 `FindWindowExW` 失败时，通过 `GetWindow(GW_CHILD)` + `GW_HWNDNEXT` 遍历 `Shell_TrayWnd` 直接子窗口并用 `GetClassNameW` 比对类名完成兜底识别。

2. **任务栏原生排布预留（`TrafficMonitor/Win11SlotReserve.cpp` + `TMTaskbarReserve/TMTaskbarReserve.cpp`）**
   - **外部标准诊断通道加载（无 `CreateRemoteThread` 远程线程注入）**：主程序启动 Win11 任务栏窗口时，由外部后台线程直接调用 Windows 自带的 `InitializeXamlDiagnosticsEx`（使用系统内置连接名 `VisualDiagConnection1`）请求 `explorer.exe` 加载同目录的纯 COM TAP 插件 `TMTaskbarReserve.dll`（DLL 仅导出标准 `DllGetClassObject` 等 COM 接口，不自行跨进程注入）。随后主程序将自身屏幕坐标、宽度与目标任务栏句柄写入共享内存（含双向心跳监控，不依赖任何第三方工具或常驻服务），并每 100ms 自检窗口父子关系与屏幕绝对位置，保证 TM 稳稳停在自己的固定槽位。
   - **兼容 UAC 提权（Standard 版以管理员身份运行）**：共享内存内核对象在创建时附带兼容 Medium IL 的安全描述符（`SECURITY_ATTRIBUTES` + SDDL，带 Medium 完整性标签，DACL 仅授权 SYSTEM、Administrators 与已认证用户 `AU`，替代 `Everyone` 收紧最小权限），因此即使 Standard 标准版因 UAC 被提升为 High IL（管理员权限）运行，Medium IL 的 `explorer.exe` 内模块也能正常打开共享内存并通信，预留不会失效。
   - 模块在 explorer 内通过公开的 XAML 诊断接口接入 Win11 任务栏可视化树，采用**双态自适应单边预留策略**，只作用于按钮排布容器 `TaskbarFrameRepeater`：永远不修改按钮对齐（保持原生 `Stretch`）、**绝不给单个应用按钮 `Taskbar.TaskListButton` 写 `MaxWidth`**、不改外层 `TaskbarFrame` 宽度（磨砂背景因此满宽连续）、不改注册表合并设置（`TaskbarAl` / `TaskbarGlomLevel` 一律不动）。
   - **态一：纯原生居中态（默认，未占满时 100% 零属性干预，`ΔX=0, ΔW=0`）**：平时 `TaskbarFrameRepeater` 的 `Margin` 与 `MaxWidth` 都保持 `ClearValue`（原生初始状态）。只要应用按钮右边缘未逼近保护红线（TM 左边缘前 12px，或无 TM 屏的系统时钟左边界前 12px），**不写入任何 `Margin` 或 `MaxWidth`**，开始按钮与应用按钮的位置和全词宽度与「完全退出 TM」时逐像素一致。
   - **态二：单边预留态（右边缘逼近红线时才切入，左墙彻底放开不挡空间）**：当应用按钮右边缘接近保护红线时，仅施加**单边 `Margin`**（右保护时只加 `Margin.Right`，左停靠保护时只加 `Margin.Left`），`MaxWidth` 始终放开（`ClearValue`），容器左边界保持 `0`：
     - 过渡区（未触发原生紧凑）：由原生 `TaskbarCollapsibleLayout` 自行把按钮排布在安全右边界以内并保持全词标签，绝不压 TM；
     - 重度拥挤（触发原生紧凑）：开始按钮直接左贴到屏幕最左 `x=0`，应用按钮铺满 `[0, 保护红线]`（比旧版对称 `MaxWidth` 把左边界焊在 237 时多出约 273px 可用宽度，左侧空间 100% 用上、大幅减少提前截字），右边缘精确停在 TM 左侧安全线以内。
   - **迟滞回差防振荡 + 原生一次性恢复不蠕动**：退出单边预留态切回纯原生居中态时，设有 90 DIP（200% 缩放下 180px）的大迟滞回差并要求按钮已退出紧凑铺满态，临界点绝不来回乒乓；恢复目标仅为 `ClearValue` 或一次固定 `Margin`，所有位置与宽度动画 100% 交由 Windows 原生排布器一次性完成，**稳态幂等绝不重复写 setter、绝不按窗口数量小步逼近**，彻底杜绝「蠕动式恢复」。
   - **切「背景透明」不复发重叠 + 三重触发稳态自检**：位置只取决于共享内存中的实时 `tmLeftPx` 与系统时钟/托盘几何，不依赖任何易漂移的按钮基线偏移；采用「输入参数变化立即投递 + 容器 `LayoutUpdated` 布局更新事件驱动（60ms 最小间隔合并去抖） + 1 秒低频兜底自检」三重触发。事件回调只通过弱引用异步投递 `PostMessage`，绝不直接重入修改 XAML 属性；切透明导致 XAML 属性或视觉树被重置后也能幂等恢复正确状态。
   - **UI 线程零 UIA 调用（杜绝宿主线程 COM 重入/死锁）**：应用按钮左右边界 `QueryAppButtonsBounds` 只在后台 `ReserveWorkerThread` 线程通过 UIA 查询并写入原子缓存，Explorer 任务栏 UI 线程执行 `ApplyFixedLayoutCore` 时只读原子值做双态判断、绝不调用任何 UIA 接口，从根本上避免在宿主 UI 线程同步触发 `WM_GETOBJECT` / COM 重入导致右键菜单、托盘面板或拖拽图标时卡顿死锁。
   - **纯异步消息派发与生命周期安全**：模块在 explorer 内为每个任务栏维护一个常驻隐藏消息窗口（`HWND_MESSAGE`），所有 XAML 属性修改任务统一通过 `PostMessage` 投递到目标窗口所属 UI 线程异步执行，跨线程参数全部由 `std::shared_ptr` 持有保活，事件订阅捕获弱引用并在 `Restore` 时在 UI 线程注销，彻底消除跨线程超时 UAF 隐患；稳态不遍历 `SnapshotRowItems`。所有间距常数统一以 DIP 定义并按 `DPI / 96` 自动缩放。
   - **双屏独立维护 + 左停靠分支支持**：主屏与副屏（`Shell_TrayWnd` / `Shell_SecondaryTrayWnd`）各自独立维护状态机与订阅句柄，互不干扰；支持 `task_bar_wnd_on_left` 左侧停靠保护镜像分支。
   - **退出即彻底还原 + 严格防重与重建重挂**：关闭「显示任务栏窗口」、退出 TM 或 TM 被强制结束（约 2 秒心跳超时）时，模块在 UI 线程注销 `LayoutUpdated` 事件并对所有曾接管的屏幕执行 `ClearValue`（清除 `Margin`、`MaxWidth`、`HorizontalAlignment` 及单按钮 `MaxWidth`），**所有清理与在途标记结算完成后才上报 `dllStatus = 3`（已还原）**，绝无「报了已还原但 Margin 残留」的情况；恢复任务带 `restoreInFlight` 原子防重与 10 秒超时自愈、计数结算析构兜底，不会因任务栏 UI 线程短暂繁忙而重复入队或泄漏计数。XAML 树失效重建（`frameDead`）时先投递 UI 线程任务注销旧订阅并复位 `eventHookActive` 后，再重新定位新树并挂接新 `LayoutUpdated`，重建后依然完整保持实时事件驱动。
3. **Direct2D 下自定义字体解析修复（`TrafficMonitor/TaskBarDlgDrawCommon.cpp`）**
   原版 `CDWriteHelper::SetFont` 直接把任务栏 `font.name` 作为字体家族名传给 `IDWriteFactory::CreateTextFormat`。对于可变字体（Variable Font）或单文件多字重字体，GDI 枚举出的字体名称往往带有字重后缀（如 `OPPO Sans 4.0 Medium`、`OPPO Sans 4.0 SemiBold`），而 DirectWrite 中的家族名（Family Name）仅为 `OPPO Sans 4.0`，`Medium` 只是 `wght=500` 的命名实例。因此原版在 GDI 下显示正常，切到 Direct2D 后因找不到该「家族」而静默回退为系统默认字体（微软雅黑）。
   本 Fork 在创建 `TextFormat` 前先通过 `IDWriteFontCollection::FindFamilyName` 检查原名称是否为 DirectWrite 有效家族名：若是（绝大多数普通字体）则完全保持原版参数不变；若不是，则调用微软官方 `IDWriteGdiInterop::CreateFontFromLOGFONT` 将 GDI `LOGFONT` 解析为实际匹配的 `IDWriteFont`，提取其所在家族的可识别名称（再次经 `FindFamilyName` 校验）与真实字重 `GetWeight()` 传入 `CreateTextFormat`，解析失败时再回退原版参数兜底。全程仅调用系统 COM 接口，不新增任何外部依赖或链接库。任务栏窗口因切「背景透明」、GDI/D2D 切换等重建时会自动走同一修复逻辑。

## 已知限制与适用范围

- **支持右侧与左侧两种停靠**：默认在任务栏右侧（贴近通知区/托盘左侧）启用右侧保护红线；若勾选「任务栏窗口在左侧显示」（`config.ini` 中 `task_bar_wnd_on_left = true` 且系统任务栏居中）使 TM 停靠左侧，会自动切换至左侧保护分支（左保护红线 = TM 右边缘 + 间距，同时保护右侧系统托盘不被挤压）。
- 任务栏总宽度有限：在任务栏未占满（原生按钮群在安全红线以内）时，按钮位置与标签宽度 100% 保持原生；只有当同时打开的窗口多到原生排布会撞上 TrafficMonitor 时，才按 Windows 原生规则压缩按钮宽度以避免重叠。
- 本方案针对 Windows 11 24H2 / 25H2 及更新预览版（已实测 Build 26100~26300 系列任务栏结构）设计；若未来 Windows 大版本彻底更换任务栏控件结构，可能需要跟进适配。

## 参与共建与上游关系

- 欢迎通过本仓库的 [Issues](https://github.com/decode-bit/TrafficMonitor/issues) 反馈问题或提交 PR。
- 作者 `zhongyang219` 及其贡献者拥有原版代码的全部版权与荣誉。「Win11 任务栏识别兜底」与「Direct2D 自定义字体解析修复」均为独立、通用的显示层 bug 修复（改动范围小、不依赖外部组件）；「任务栏槽位预留」因涉及 explorer 内 XAML 排布调整，以独立 Fork 形式维护，供社区自由使用与参考。所有改动仅发布于本 Fork，不向原作者提交 PR 或 Issue。
- 云端自动编译：推送到 `master` 后，GitHub Actions 工作流 [`.github/workflows/build-avoid.yml`](.github/workflows/build-avoid.yml) 会自动编译槽位 DLL、Standard x64 与 Lite x64，并自动更新 `v1.86-avoid` Release 页面。

---

# 以下是原版官方 README（保留自上游 zhongyang219/TrafficMonitor）
**简体中文 | [English](./README_en-us.md)**

[![Badge](https://img.shields.io/badge/link-996.icu-%23FF4D5B.svg?style=flat-square)](https://996.icu/#/en_US)
[![LICENSE](https://img.shields.io/badge/license-Anti%20996-blue.svg?style=flat-square)](https://github.com/996icu/996.ICU/blob/master/LICENSE)
[![GitHub Workflow Status](https://img.shields.io/github/actions/workflow/status/zhongyang219/TrafficMonitor/main.yml?branch=master&label=Release%20CI&logo=github&style=flat-square)](https://github.com/zhongyang219/TrafficMonitor/actions?query=workflow:"Release+CI")
[![GitHub release](https://img.shields.io/github/release/zhongyang219/TrafficMonitor.svg?style=flat-square)](https://github.com/zhongyang219/TrafficMonitor/releases/latest)

<a href="https://hellogithub.com/repository/5ef48af2b2794d4798b17d6539ec7305" target="_blank"><img src="https://api.hellogithub.com/v1/widgets/recommend.svg?rid=5ef48af2b2794d4798b17d6539ec7305&claim_uid=CeVqou2T1dIvfQP" alt="Featured｜HelloGitHub" style="width: 250px; height: 54px;" width="250" height="54" /></a>

# TrafficMonitor 简介

Traffic Monitor是一款用于Windows平台的网速监控悬浮窗软件，可以显示当前网速、CPU及内存利用率，支持嵌入到任务栏显示，支持更换皮肤、历史流量统计等功能。

# 相关链接：

请[点击此处](https://github.com/zhongyang219/TrafficMonitor/releases/latest)下载TrafficMonitor的最新版本。

备用链接：[百度网盘下载](https://pan.baidu.com/s/15PMt7s-ASpyDwtS__4cUhg) 提取码：`ou0m`

国内用户如果遇到Github下载缓慢的问题，可以[点击此处](https://gitee.com/zhongyang219/TrafficMonitor)转到此项目在Gitee上的页面。

如果遇到问题，请[点击此处](./Help.md)查看常见问题。

你也可以[点击此处](https://github.com/zhongyang219/TrafficMonitor/actions?query=workflow:"Release+CI")下载TrafficMonitor的预发行构建版本。

从1.80版本开始，TrafficMonitor加入了温度监控功能，如果你不需要温度监控功能，并且在使用1.80以上版本中遇到了问题，建议下载不含温度监控的版本（Lite版本）。（在Release页面找到文件名包含`Lite`的版本。）

TrafficMonitor依赖于Microsoft Visual C++ 运行环境，如果程序启动时提示“找不到MSVC*.dll”，请点击以下链接下载并安装Microsoft Visual C++ 运行环境。

[最新支持的 Visual C++ 可再发行程序包下载 | Microsoft Docs](https://docs.microsoft.com/zh-CN/cpp/windows/latest-supported-vc-redist?view=msvc-170)

# 版本说明

TrafficMonitor提供了标准版和Lite版两种版本可用。标准版包含了所有的功能，Lite版本则不包含温度监控、显卡利用率、硬盘利用率等硬件监控功能。标准版运行需要管理员权限，而Lite版本则不需要。

如果没有监控温度等硬件信息的需要，建议使用Lite版。

以下是两个版本功能对比。

| 功能                          | 标准版 | Lite版 |
| ----------------------------- | ------ | ------ |
| 网速监控                      | ✔      | ✔      |
| CPU、内存利用率          | ✔      | ✔      |
| CPU、显卡、硬盘、主板温度监控  | ✔      | ❌      |
| CPU频率监控 | ✔ | ✔ |
| 显卡利用率监控                | ✔      | ✔     |
| 硬盘利用率监控                | ✔      | ✔     |
| 网络详细信息                  | ✔      | ✔      |
| 插件系统                      | ✔      | ✔      |
| 主窗口更换皮肤                | ✔      | ✔      |
| 需要管理员权限                | 是     | 否     |

注：从1.86版本开始，TrafficMonitor Lite版也提供了显卡和硬盘利用率监控功能，相比标准版仅少了温度监控功能。后续TrafficMonitor中的温度监控功能将不再维护，TrafficMonitor将不再提供标准版，仅提供Lite版。温度监控功能已经迁移到了[硬件监控插件](https://github.com/zhongyang219/TrafficMonitorPlugins/blob/main/download/plugin_download.md#%E7%A1%AC%E4%BB%B6%E7%9B%91%E6%8E%A7%E6%8F%92%E4%BB%B6)，如果需要使用温度监控功能，请下载硬件监控插件。

# 主要特性

* 显示当前实现网络传输速率、CPU和内存占用率
* 如果电脑有多个网卡，支持自动和手动选择网络连接
* 查看网络详细信息
* 支持嵌入到任务栏显示
* 支持更换皮肤和自定义皮肤
* 历史流量统计
* 硬件信息监控
* 插件系统
# 使用说明

**[点击这里](https://github.com/zhongyang219/TrafficMonitor/wiki)转到Wiki页面查看关于TrafficMonitor的详细说明文档。**

# 截图

主悬浮窗：
![](./Screenshots/main1.png)

右键菜单：
![](./Screenshots/main.png)

任务栏窗口：

![](./Screenshots/taskbar.PNG)

多彩皮肤：
<img src="./Screenshots/skins.PNG" style="zoom:80%;" />

# 如何使用
程序启动后在会在屏幕中显示一个显示网速的悬浮窗。在悬浮窗上点击鼠标右键可以弹出右键菜单。

TrafficMonitor支持将信息显示到任务栏。但是TrafficMonitor默认只显示主窗口（悬浮窗），如果需要让它嵌入到任务栏显示，请在右键菜单中选择“显示任务栏窗口”命令。

任务栏窗口支持自定义显示项目，默认情况下只显示网速，如果需要显示CPU和内存利用率等其他信息，请在任务栏窗口右键菜单中选择“显示设置”，在弹出的“显示设置”对话框中勾选需要显示的项目，如下图所示：

<img src="./Screenshots/taskbar_item_settings.png" style="zoom:80%;" />

# 自定义皮肤
<img src="./Screenshots/selecte_skin.png" style="zoom:80%;" />

在主窗口或通知区图标右键菜单上选择“其他功能”——“更换皮肤”可以打开更换皮肤界面。[点击此处](https://github.com/zhongyang219/TrafficMonitorSkin/blob/master/皮肤下载.md)可以下载更多皮肤。用户还可以根据自己的需要编辑自己的皮肤。

皮肤文件放在程序所在目录的`skins`目录下，每个皮肤被放到单独的文件夹下，文件夹的名称就是皮肤的名称。

其中`background.bmp`和`background_l.bmp`是背景图片，`skin.ini`是皮肤的配置文件，可以通过`skin.ini`指定文本颜色、字体、皮肤作者、每个项目的大小和位置等信息。

从1.80版本开始增加了xml格式的皮肤配置文件`skin.xml`，只有xml格式的皮肤配置文件才支持温度和显卡使用率显示。

从1.85版本开始增加了对png格式背景图片的支持，你可以使用png格式来制作带透明背景的皮肤，背景图片的文件名为`background.png`和`background_l.png`。

详细的皮肤制作教程请点击以下链接：

[皮肤制作教程 · zhongyang219/TrafficMonitor Wiki (github.com)](https://github.com/zhongyang219/TrafficMonitor/wiki/皮肤制作教程)

# 选项设置
<img src="./Screenshots/option.jpg" style="zoom:80%;" />

在右键菜单选择“选项...”可以进入选项设置。在选项设置对话框中，可以单独设置主窗口和任务栏窗口的文本颜色、字体、背景颜色、网速单位、显示的文本等。

在“常规设置”选项卡中，可以设置是否在程序时自动检查更新，以及是否需要在开机是自动运行。可以设置在什么时候需要发出消息通知。

从1.72版本开始，支持每个项目文本颜色单独设置。勾选“指定每个项目的颜色”后，点击“文本颜色”右边的颜色框，会弹出详细颜色设置的对话框，可以在这里单独指定每个项目的颜色。

# 插件系统

从1.82版本开始增加了插件系统，插件dll必须放在“TrafficMonitor.exe”同级目录的“plugins”目录下。程序启动后，插件会自动加载。你可以在右键菜单“更多功能”——“插件管理”中查看并管理已加载的插件。

关于如何开发TrafficMonitor的说明，请参见[插件开发指南 · zhongyang219/TrafficMonitor Wiki (github.com)](https://github.com/zhongyang219/TrafficMonitor/wiki/插件开发指南)。

要下载TrafficMonitor插件，请[点击这里](https://github.com/zhongyang219/TrafficMonitorPlugins/blob/main/download/plugin_download.md)。

# 关于硬件监控功能

从1.80版本开始，TrafficMonitor加入了硬件监控功能（包括温度监控和显卡使用率监控、CPU频率监控），它使用了第三方开源库[LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor)。如果你在使用温度监控功能时遇到了问题，请[点击这里](./Help.md#13-关于trafficmonitor温度监控的问题)。

需要注意的是，温度监控功能默认是关闭的，如果你要使用TrafficMonitor的温度监控功能，请到[“选项设置”-“常规设置”-“硬件监控”](https://github.com/zhongyang219/TrafficMonitor/wiki/选项设置#硬件监控)中开启。

**注意：硬件监控功能（包括温度监控和显卡使用率监控）可能存在一些问题，它可能会占用更多的CPU和内存。据部分用户反馈，开启温度功能后会导致程序崩溃和系统死机等问题，请在知晓以上风险后再决定开启硬件监控功能。否则，请不要使用硬件监控功能。**

# 更新日志

**[点击此处查看更新日志](./UpdateLog/update_log.md)**

# 声明

域名`www.trafficmonitor.cn`和作者本人**没有任何关系**，TrafficMonitor目前并没有官网，任何所谓的“TrafficMonitor官网”都是盗版网站，请不要访问此类网站，也不要通过此类网站下载TrafficMonitor。TrafficMonitor仅通过以下渠道向用户提供：

* [GitHub页面（github.com/zhongyang219/TrafficMonitor）](https://github.com/zhongyang219/TrafficMonitor)
* [Gitee页面（gitee.com/zhongyang219/TrafficMonitor）](https://gitee.com/zhongyang219/TrafficMonitor)
* [作者本人的百度网盘共享链接](https://pan.baidu.com/s/15PMt7s-ASpyDwtS__4cUhg) 提取码：`ou0m`

