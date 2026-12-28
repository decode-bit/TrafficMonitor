**简体中文 | [English](./README_en-us.md)**

# TrafficMonitor · Win11 增强修复版

> 基于 [zhongyang219/TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor) 维护的 Win11 修复版：解决任务栏压图标、悬停提示丑/被切、多屏与左停靠乱跳等痛点，并补上显存监控和一批上游稳定性修复。

[![GitHub release](https://img.shields.io/github/v/release/decode-bit/TrafficMonitor?label=%E6%9C%80%E6%96%B0%E7%89%88%E6%9C%AC&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/releases/latest)
[![Build Avoid](https://img.shields.io/github/actions/workflow/status/decode-bit/TrafficMonitor/build-avoid.yml?branch=master&label=%E6%89%8B%E5%8A%A8%E6%9E%84%E5%BB%BA&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/actions/workflows/build-avoid.yml)

![修复后任务栏效果：应用图标完整显示、流量监控有独立位置、磨砂背景连续](Screenshots/Win11_Slot_Reserve_Preview.png)

## 相比官方原版，主要改了什么？

- **任务栏不再压图标（支持全组合）**：主屏 / 副屏、任务栏靠左 / 靠右、贴边 / 靠近图标 6 种组合都稳稳避让——窗口少时图标严格居中不动，窗口挤满时自动在两侧留出对称空隙，开关窗口丝滑不抽动，磨砂背景连续不断层（解决原项目 [#1306](https://github.com/zhongyang219/TrafficMonitor/issues/1306)、[#850](https://github.com/zhongyang219/TrafficMonitor/issues/850)、[#1129](https://github.com/zhongyang219/TrafficMonitor/issues/1129)、[#1309](https://github.com/zhongyang219/TrafficMonitor/issues/1309)、[#1718](https://github.com/zhongyang219/TrafficMonitor/issues/1718)）。退出软件后自动还原系统原样，不用改系统设置。
- **Win11 原生毛玻璃悬停提示**：不再被任务栏切半或被普通窗口遮挡，带淡入淡出和细腻磨砂感；任务栏悬停提示可单独勾选想看的内容，已显示在任务栏里的项目自动跳过不重复。
- **新增显存监控**：支持显存用量（`GB`）与占用率（`%`），可自动或手动选择显卡，**标准版和 Lite 版都能用**。
- **字体渲染修复**：开启平滑字体（Direct2D）后，`OPPO Sans Medium` 这类带粗细名字的字体不再失效变回微软雅黑。
- **更稳、少打扰（合入上游修复）**：断电不易丢配置（[#2300](https://github.com/zhongyang219/TrafficMonitor/issues/2300)）、休眠唤醒少卡死（[#1126](https://github.com/zhongyang219/TrafficMonitor/issues/1126)、[#1784](https://github.com/zhongyang219/TrafficMonitor/issues/1784)、[#2056](https://github.com/zhongyang219/TrafficMonitor/issues/2056)）、温度出错后台重试不弹框（[#2000](https://github.com/zhongyang219/TrafficMonitor/issues/2000)）、长文本悬停不崩溃（[#2413](https://github.com/zhongyang219/TrafficMonitor/issues/2413)）、大字号/超长数字不切边（[#2415](https://github.com/zhongyang219/TrafficMonitor/issues/2415)、[#2446](https://github.com/zhongyang219/TrafficMonitor/issues/2446)、[#2220](https://github.com/zhongyang219/TrafficMonitor/issues/2220)）、关机不拦路。

<details>
<summary>查看更多实机截图（全宽任务栏 / 副屏效果）</summary>

![修复后全宽任务栏实拍](Screenshots/Win11_Slot_Reserve_Full.png)

![副屏居中且不压时钟日期](Screenshots/Win11_Slot_Reserve_Secondary.png)

</details>

## 下载：选哪个版本？

请从本仓库页面下载：[最新版本](https://github.com/decode-bit/TrafficMonitor/releases/latest) ｜ [全部历史版本](https://github.com/decode-bit/TrafficMonitor/releases)

- **`Lite` 版**（`-Lite-x64.zip`，**推荐**）：能看网速、CPU、内存、显卡/显存、硬盘、CPU 频率；**不需要管理员权限**，不含温度驱动，一般不被杀软误报。
- **`Standard` 版**（`-Standard-x64.zip`）：多出 CPU / 显卡 / 硬盘**温度监控**，需要管理员权限运行。

> 启动若提示缺 `MSVC*.dll`，安装微软 [VC++ 运行库](https://learn.microsoft.com/zh-cn/cpp/windows/latest-supported-vc-redist) 即可。

## 安装与升级

- **全新安装**：整包解压，保持 `TrafficMonitor.exe` 和 `TMTaskbarReserve.dll` 在同一目录，打开后右键勾选「显示任务栏窗口」。
- **覆盖升级**：
  1. 右键托盘图标，彻底退出旧版 TrafficMonitor。
  2. 打开任务管理器，重启一次「**Windows 资源管理器**」（解除旧版 `TMTaskbarReserve.dll` 占用）。
  3. 覆盖新包里的文件（Standard 版一并覆盖 `OpenHardwareMonitorApi.dll`），保留原有 `config.ini` 和 `skins` 文件夹即可。

## 临时关闭任务栏避让

先彻底退出软件，编辑 `config.ini`，在 `[config]` 下加一行后重新启动（改回 `1` 或删除即可恢复）：

```ini
[config]
win11_slot_reserve = 0
```

## 相关链接

- [更新日志](./UpdateLog/update_log.md) ｜ [问题反馈 (Issues)](https://github.com/decode-bit/TrafficMonitor/issues) ｜ [常见问题（原项目）](./Help.md)
- [原项目主页与皮肤/插件说明 (zhongyang219/TrafficMonitor)](https://github.com/zhongyang219/TrafficMonitor)
- 发版由 [`.github/workflows/build-avoid.yml`](.github/workflows/build-avoid.yml) 手动触发构建（提交代码不会自动触发）。
