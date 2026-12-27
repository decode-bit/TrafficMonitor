**简体中文 | [English](./README_en-us.md)**

# TrafficMonitor · Win11 增强修复版

> 本仓库基于原作者 [zhongyang219/TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor) 修改维护，主要解决 **Windows 11（24H2 / 25H2 及以上）任务栏窗口与系统图标重叠** 的问题，顺便把悬停提示做成 Win11 原生风格，并合入了一批社区稳定性修复。下方完整保留了原作者的项目介绍。

[![GitHub release](https://img.shields.io/github/v/release/decode-bit/TrafficMonitor?label=%E4%BF%AE%E5%A4%8D%E7%89%88%20Release&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/releases/latest)
[![Build Avoid](https://img.shields.io/github/actions/workflow/status/decode-bit/TrafficMonitor/build-avoid.yml?branch=master&label=%E4%BA%91%E7%AB%AF%E7%BC%96%E8%AF%91&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/actions/workflows/build-avoid.yml)

## 效果预览

测试环境：Windows 11 Build 26300，4K 分辨率（200% 缩放），实机截图。

![修复后任务栏效果：应用图标完整显示、流量监控有独立位置、磨砂背景连续](Screenshots/Win11_Slot_Reserve_Preview.png)

<details>
<summary>点击查看全宽任务栏实拍</summary>

![修复后全宽任务栏实拍](Screenshots/Win11_Slot_Reserve_Full.png)

</details>

副屏没有开启流量监控时也会正常居中保护，不会压住右侧时钟和日期：

![副屏居中且不压时钟日期](Screenshots/Win11_Slot_Reserve_Secondary.png)

## 这个版本改了什么

- **任务栏不再打架**：给流量监控留出独立位置，不遮字、磨砂背景不断层。平时不影响其他图标位置；窗口开得太多时，系统会自动缩窄图标给它让位。支持主副双屏和左右停靠，退出软件后自动还原，不改你的系统合并设置。
- **悬停提示像系统自带**：鼠标放上去不再被任务栏截断或闪烁，带 Win11 原生磨砂颗粒感和顺滑淡入淡出，弹出时也不会把旁边的应用图标挤偏。
- **自定义字体不失效**：开启 Direct2D 渲染后，带粗细后缀的字体（比如 `OPPO Sans 4.0 Medium`）也能正常显示，不再偷偷变回默认微软雅黑。
- **更稳更省心**：合入了上游社区精选修复——断电不容易丢配置、跨天不误删历史流量、不阻止系统关机、休眠唤醒不卡死、温度读取出错不反复弹窗，大字号和超长数字也不再被切边。

## 下载与版本选择

请到本仓库的专属页面下载（**别下错成下方原版链接的包**，原版不包含这些 Win11 修复）：

- **最新版本**：https://github.com/decode-bit/TrafficMonitor/releases/latest
- **历史版本**：https://github.com/decode-bit/TrafficMonitor/releases

打开页面后，在底部附件里二选一：

- **Standard 版（`-Standard-x64.zip`）**：可以看 CPU / 显卡 / 硬盘温度，需要管理员权限运行。
- **Lite 版（`-Lite-x64.zip`）**：不能看温度（网速、CPU、内存、显卡/硬盘占用和 CPU 频率都有），**不用管理员权限，不含温度驱动，一般不会被杀毒软件误报**。不需要看温度的话，直接下这版更省心。

## 怎么安装和升级

1. **全新安装**：把压缩包整个解压到任意文件夹，保证 `TrafficMonitor.exe` 和 `TMTaskbarReserve.dll` 待在同一个文件夹里，运行后右键开启「显示任务栏窗口」就行。
2. **覆盖升级**：
   - 先**彻底退出**旧版 TrafficMonitor（右键托盘图标 → 退出）。
   - 去任务管理器**重启一次「Windows 资源管理器」**（避免旧版 `TMTaskbarReserve.dll` 正被系统占用，覆盖时提示文件正在使用）。
   - 把新压缩包里的文件复制进去覆盖（Standard 版记得把 `OpenHardwareMonitorApi.dll` 也一起覆盖），保留你自己的 `config.ini` 和皮肤文件夹不动，再重新打开即可。

## 想临时关掉任务栏避让？

彻底退出 TrafficMonitor 后，打开 `config.ini`，在 `[config]` 下面加上这一行并保存，再重新打开就行：

```ini
[config]
win11_slot_reserve = 0
```

想恢复默认避让，改成 `1` 或者删掉这行重新启动即可。（请务必先退出软件再改，不然退出时会被软件覆盖回去。）

## 更新日志与说明

- 详细改动记录见 [更新日志](./UpdateLog/update_log.md) 和 [Releases 页面](https://github.com/decode-bit/TrafficMonitor/releases)。
- 反馈问题或提建议请到 [Issues](https://github.com/decode-bit/TrafficMonitor/issues)。
- 本仓库为社区维护分支，原版版权与荣誉归原作者 `zhongyang219` 及贡献者所有。新版安装包通过 GitHub Actions [`.github/workflows/build-avoid.yml`](.github/workflows/build-avoid.yml) 手动触发编译并发布（不会在每次提交后自动发版）。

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

