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
| 开启「显示任务栏窗口」后 | 压在 QQ、Clash、浏览器等任务栏按钮上 | **从一开始预留固定槽位**，按钮群排在 TrafficMonitor 左侧，**零重叠** |
| TrafficMonitor 显示内容 | 被按钮遮挡 | **完整显示**（不精简、不隐藏任何监测项） |
| 任务栏磨砂背景 | 压盖或剪短背景导致右侧露出壁纸断层 | **全宽连续无断层**（不压外层任务栏背景控件） |
| 其他任务栏按钮标签 | 被覆盖遮挡 | 常规短/中标签（如 `Steam`、`QQ` 等）完整显示全词；超长网页标题正常省略；开窗/关窗数量变化时自动收紧或回弹 |
| 系统任务栏合并设置（`TaskbarGlomLevel`） | — | **完全不修改** |
| 退出 / 异常崩溃后 | — | **1~2 秒内自动清除全部修改**，任务栏按钮恢复原样；重启软件自动恢复预留 |

## 下载与安装

前往本 Fork 的专属 Release 页面下载（**请勿下载上方原版链接中的官方包**，原版包不含此修复）：

👉 **https://github.com/decode-bit/TrafficMonitor/releases/tag/v1.86-avoid**

- **Standard x64（标准版，支持温度监控）**：[`TrafficMonitor-V1.86-Avoid-Standard-x64.zip`](https://github.com/decode-bit/TrafficMonitor/releases/download/v1.86-avoid/TrafficMonitor-V1.86-Avoid-Standard-x64.zip)（需要管理员权限运行）
- **Lite x64（Lite 版，无温度监控）**：[`TrafficMonitor-V1.86-Avoid-Lite-x64.zip`](https://github.com/decode-bit/TrafficMonitor/releases/download/v1.86-avoid/TrafficMonitor-V1.86-Avoid-Lite-x64.zip)

### 安装步骤

1. **全新使用**：解压 zip 到任意文件夹，**确保 `TMTaskbarReserve.dll` 与 `TrafficMonitor.exe` 始终在同一个目录**，然后运行 `TrafficMonitor.exe`，在设置中正常勾选「显示任务栏窗口」即可。
2. **覆盖已有安装**：先**完全退出**正在运行的旧版 TrafficMonitor（右键托盘图标 → 退出），再把压缩包内的 `TrafficMonitor.exe` 和 `TMTaskbarReserve.dll` 复制进去覆盖（保留你原有的 `config.ini`、皮肤、`language` 文件夹及硬件监控库不动），重新启动即可。
3. 本功能**默认自动开启**，无需修改系统设置。

### 如何临时关闭区域预留？

如需恢复纯原版行为，关闭 TrafficMonitor 后，打开 `config.ini` 在 `[config]` 段添加或修改：

```ini
[config]
win11_slot_reserve = 0
```

保存后重新启动 TrafficMonitor 即可（`win11_slot_reserve = 1` 为默认开启）。

## 技术原理（供开发者与开源社区参考）

本方案由两部分组成，代码均在本仓库内完全公开：

1. **Win11 任务栏识别兜底（`TrafficMonitor/TrafficMonitor.cpp`）**
   在新版 Windows 11（实测 Build 26300.9974）中，`Windows.UI.Composition.DesktopWindowContentBridge` 窗口真实存在于 `Shell_TrayWnd` 的子窗口列表中，但 Win32 `FindWindowExW` / `FindWindowW` 按类名查找会持续返回空句柄。官方原版 `CheckWindows11Taskbar()` 仅依赖该接口判断，导致 100% 误判为 Win10 并创建 `CClassicalTaskbarDlg` 去移动经典任务栏部件。本修复在 `FindWindowExW` 失败时，通过 `GetWindow(GW_CHILD)` + `GW_HWNDNEXT` 遍历 `Shell_TrayWnd` 直接子窗口并用 `GetClassNameW` 比对类名完成兜底识别。

2. **任务栏原生排布预留（`TrafficMonitor/Win11SlotReserve.cpp` + `TMTaskbarReserve/TMTaskbarReserve.cpp`）**
   - 主程序启动 Win11 任务栏窗口时，通过共享内存与资源管理器（explorer）内的轻量协调模块通信，并负责在同目录自动挂载、心跳监控与退出释放 `TMTaskbarReserve.dll`（不依赖第三方注入工具或常驻服务）。
   - 模块在 explorer 内通过公开的 XAML 诊断接口接入 Win11 任务栏可视化树，仅调整按钮排布容器 `TaskbarFrameRepeater` 的水平对齐、边距与最大宽度，以及应用按钮 `Taskbar.TaskListButton` 的 `MaxWidth` 上限，**不替换布局器、不改 `TaskbarFrame` 外层尺寸（因此磨砂背景完整）、不改注册表合并设置**。
   - **TM 所在屏紧贴 TM 紧凑排布（零大空白、不贴死左边缘）**：TM 所在屏幕的按钮容器以右对齐（`HorizontalAlignment.Right`）运行，右边缘通过固定 `Margin.Right` 精确钉在 TM 窗口左边缘前 12px 安全线上。按钮群紧贴 TM 向左紧凑生长：按钮较少时开始徽标自然落在屏幕中间偏左的原生居中附近（不挤死在任务栏最左端），按钮增多时向左延伸并用满左侧全部可用空间；只要空间允许，每个短中标签都保持全词宽档，**按钮与 TM 之间永远没有大空白**。右侧余量只可能出现在任务栏左侧空闲区，绝不横在按钮和 TM 之间。
   - **无 TM 屏正中心居中 + 托盘/时钟硬边界保护（双屏同时受管）**：未显示 TM 的另一块屏幕同样处于保护之下，不做「切走即放弃保护」。该屏按钮保持以屏幕几何中心居中（`HorizontalAlignment.Center`），通过固定对称左右 `Margin` 圈定居中区间，并借助系统 UI Automation 每 2 秒实测本屏 `SystemTray.*`（托盘隐藏图标箭头、托盘图标、输入法、网络/音量、时钟）最左元素的真实左边界，保证按钮区右边缘绝不越过托盘或时钟前 12px——彻底解决「TM 显示在 A 屏时，B 屏按钮压托盘图标或压日期」的问题。
   - **固定温和上限 + 原生一次性动画恢复（无蠕动闭环）**：给应用按钮设置**恒定不变**的温和宽度上限 126 DIP（200% 缩放下 252px），该值高于 WorkBuddy（230px）、Clash Traffic（234px）等常见短/中标签的自然宽度，保证其完整全词，同时适度收窄超长网页标题的自然宽度。设好后数值**永不随窗口数量动态调整**，稳态下绝不重复写按钮属性，把排版与动画 100% 交还给 Windows 原生 TaskbarCollapsibleLayout：窗口增多时由系统原生档位一次性压缩且不越过预留边界；关窗减少时由系统原生 XAML 动画**一次性干净恢复**，彻底避免外部闭环小步慢爬或反复改参导致的「一弹一弹 / 蠕动式恢复」。
   - **原地重建不断流（切换「背景透明」等设置零重叠、零弹跳）**：在任务栏窗口设置里修改「背景透明」等参数触发任务栏窗口原地重建时，旧窗口析构只分离（Detach）而不立即释放预留，模块通过心跳与屏幕落位校验持续锁定原槽位与已测准的右侧系统区基线（不因重建重复采样漂移）；真正退出、关闭任务栏窗口或被强杀时，模块在 2 秒心跳超时后自动通过 `ClearValue` 清除全部本地修改属性，使系统原生样式与居中排布完整、一次性接管。
   - **实时屏幕坐标自校准与双屏独立维护**：主程序每 100ms 校验自身实时父子关系（`GetAncestor(GA_PARENT)`）与屏幕绝对位置，按目标父窗口 `ClientToScreen` 精确换算落位，任何偏移超过 2px 立即拉回；开启「在副显示器上显示任务栏窗口」时，自动识别副屏 `Shell_SecondaryTrayWnd`，通过系统 UI Automation 读取副屏时钟按钮真实左边界并留出安全间距。模块内部为每一块任务栏分别维护独立的 Frame/Repeater 绑定与原生基线快照，切换主/副屏显示时仅切换各屏的角色参数，不清空任何屏幕的保护状态，两块屏同时得到保护；只有用户真正关闭任务栏窗口、关闭预留或 TM 退出时，才一次性把两块屏各自还原到最初保存的原生边距、对齐与宽度上限。

## 已知限制与适用范围

- 默认在**任务栏窗口位于右侧（贴近系统通知区/托盘左侧）**时启用预留；若手动开启「任务栏窗口在左侧显示」，为避免干扰左侧排布会自动停用预留。
- 任务栏总宽度有限，在同时打开非常多窗口时，物理上优先保证 **TrafficMonitor 完整不重叠 + 常规短中标签全词显示**，超长网页标题的省略号可能会多截几个字符。
- 本方案针对 Windows 11 24H2 / 25H2 及更新预览版（已实测 Build 26100~26300 系列任务栏结构）设计；若未来 Windows 大版本彻底更换任务栏控件结构，可能需要跟进适配。

## 参与共建与上游关系

- 欢迎通过本仓库的 [Issues](https://github.com/decode-bit/TrafficMonitor/issues) 反馈问题或提交 PR。
- 作者 `zhongyang219` 及其贡献者拥有原版代码的全部版权与荣誉。其中「Win11 任务栏识别兜底」属于纯 Win32 通用 bug 修复，非常欢迎上游直接采纳；「任务栏槽位预留」因涉及 explorer 内 XAML 排布调整，暂以独立 Fork 形式维护，供社区自由使用与参考。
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

