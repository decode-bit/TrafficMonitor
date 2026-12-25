**[简体中文](./README.md) | English**

# TrafficMonitor · Windows 11 Taskbar Overlap Fix (Community Fork)

> This repository is a fork of [zhongyang219/TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor), dedicated to fixing the issue where enabling **"Show Taskbar Window"** on **Windows 11 (especially Build 26100 / 26200 / 26300 and newer)** causes the TrafficMonitor widget to **overlap other taskbar buttons**. The original project README is preserved in full below.

[![GitHub release](https://img.shields.io/github/v/release/decode-bit/TrafficMonitor?label=Fix%20Release&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/releases/tag/v1.86-avoid)
[![Build Avoid](https://img.shields.io/github/actions/workflow/status/decode-bit/TrafficMonitor/build-avoid.yml?branch=master&label=Cloud%20Build&logo=github&style=flat-square)](https://github.com/decode-bit/TrafficMonitor/actions/workflows/build-avoid.yml)

## Preview (Real Screenshots)

Tested on Windows 11 Build 26300.9974 at 3840×2160 (200% DPI scaling).

![Taskbar with native slot reserved for TrafficMonitor](Screenshots/Win11_Slot_Reserve_Preview.png)

<details>
<summary>Click to view full-width 3840px taskbar screenshot</summary>

![Full taskbar screenshot](Screenshots/Win11_Slot_Reserve_Full.png)

</details>

## What This Fork Fixes

| Item | Official v1.86 | This Fork |
| --- | --- | --- |
| Win11 taskbar detection on new builds | `FindWindowExW` fails on newer Win11 and **misdetects Win11 as Win10**, routing to legacy taskbar logic | Falls back to enumerating `Shell_TrayWnd` child window class names, **correctly entering the Win11 path** |
| Taskbar window overlap | Covers app buttons like QQ, Clash, browsers | **Reserves a dedicated slot from the start** via native button-row layout, **zero overlap** |
| TrafficMonitor content | Hidden under buttons | **Fully displayed** (no stripped items, no hiding) |
| Acrylic taskbar background | Clipped or covered, exposing wallpaper seams | **Continuous and intact** across the entire taskbar |
| App button positions & widths (non-full taskbar) | Covered by widget | **Identical to when TM is fully exited** (measured `ΔX=0, ΔW=0` per button): native centering and native full-text widths |
| When taskbar becomes crowded | Buttons extend underneath TM and overlap | Only when buttons would cross the safety line before TM does Windows' native compact layout compress labels; closing windows restores them via native one-shot XAML animations |
| System combine setting (`TaskbarGlomLevel`) | — | **Never modified** |
| Exit / crash recovery | — | **Restores original taskbar layout within 1–2 seconds** (even after force-killing TrafficMonitor) |
| Custom fonts under Direct2D rendering | Face names carrying a weight suffix (e.g. `OPPO Sans 4.0 Medium`) are passed directly as a DirectWrite family name; when not found, DirectWrite silently falls back to the default font (Microsoft YaHei) | **Fixed font resolution**: first checks whether the name is a valid DirectWrite family; if not, resolves the real family name and weight via Microsoft's `IDWriteGdiInterop::CreateFontFromLOGFONT` (Medium→500, SemiBold→600, etc.), matching GDI glyphs. Regular fonts keep original behavior |

## Download & Installation

Download from **this fork's dedicated release** (do **not** use the official release links further down—those do not contain this fix):

👉 **https://github.com/decode-bit/TrafficMonitor/releases/tag/v1.86-avoid**

- **Standard x64 (with temperature monitoring)**: [`TrafficMonitor-V1.86-Avoid-Standard-x64.zip`](https://github.com/decode-bit/TrafficMonitor/releases/download/v1.86-avoid/TrafficMonitor-V1.86-Avoid-Standard-x64.zip) (requires administrator privileges)
- **Lite x64 (without temperature monitoring)**: [`TrafficMonitor-V1.86-Avoid-Lite-x64.zip`](https://github.com/decode-bit/TrafficMonitor/releases/download/v1.86-avoid/TrafficMonitor-V1.86-Avoid-Lite-x64.zip)

### Steps

1. **Fresh install**: Extract the zip anywhere. Keep **`TMTaskbarReserve.dll` in the same folder as `TrafficMonitor.exe`**. Run `TrafficMonitor.exe` and enable "Show Taskbar Window" as usual.
2. **Upgrade over an existing install**: Fully **exit** the running old TrafficMonitor first (right-click tray icon → Exit). Copy `TrafficMonitor.exe` and `TMTaskbarReserve.dll` from the zip into your existing folder, keeping your original `config.ini`, skins, `language` folder, and hardware monitoring DLLs untouched. Then start it again.
   - **Note (DLL locked by explorer)**: Once loaded for slot reservation, `TMTaskbarReserve.dll` stays resident inside `explorer.exe` (it intentionally never unloads itself at runtime), so overwriting it directly may fail with "file in use". Before upgrading over a previous install, **restart Windows Explorer** (Task Manager → "Windows Explorer" → "Restart"), or rename the old `TMTaskbarReserve.dll` aside and copy in the new one, then launch the new TrafficMonitor.
3. The slot reservation is **enabled automatically by default**.

### How to Disable Slot Reservation

Close TrafficMonitor, edit `config.ini` under `[config]`, and set:

```ini
[config]
win11_slot_reserve = 0
```

Save and restart TrafficMonitor (`1`/`true` is default enabled; `0`/`false` disables it).

This option is integrated into TrafficMonitor's native `LoadConfig` / `SaveConfig` pipeline: portable mode reads and writes `config.ini` beside the executable, while non-portable (AppData) mode uses `%APPDATA%\TrafficMonitor\config.ini` without cross-path interference. Always edit `config.ini` **while TrafficMonitor is closed**, so `SaveConfig` does not overwrite your edit on exit.

## How It Works (For Developers)

1. **Reliable Win11 Taskbar Detection (`TrafficMonitor/TrafficMonitor.cpp`)**: On newer Windows 11 builds, `FindWindowExW` fails to find `Windows.UI.Composition.DesktopWindowContentBridge` even though it exists as a direct child of `Shell_TrayWnd`. When `FindWindowExW` fails, we enumerate direct child windows with `GetWindow` + `GetClassNameW` so the Win11 branch (`CWin11TaskbarDlg`) is reliably selected.
2. **Native Layout Slot Reservation (`TrafficMonitor/Win11SlotReserve.cpp` + `TMTaskbarReserve/TMTaskbarReserve.cpp`)**:
   - **External XAML diagnostics loading (no `CreateRemoteThread`)**: Instead of remote-thread injection, the main executable calls the Windows built-in `InitializeXamlDiagnosticsEx` entry point directly from a background thread (using the system's own `VisualDiagConnection1` connection name) to ask `explorer.exe` to load the companion COM TAP DLL `TMTaskbarReserve.dll` placed beside `TrafficMonitor.exe` (the DLL itself is a pure COM in-process handler exporting `DllGetClassObject`, with zero self-injection). Coordinates and taskbar handles are shared over a named file mapping with bidirectional heartbeat watchdog.
   - **UAC elevation safe (Standard build run as administrator)**: The shared memory mapping is created with `SECURITY_ATTRIBUTES` and an SDDL security descriptor carrying a Medium integrity label and a least-privilege DACL granting access only to SYSTEM, Administrators, and Authenticated Users (`AU` instead of `Everyone`), so a Medium IL `explorer.exe` and its in-process module can open and read/write it even when the Standard build runs elevated at High IL—slot reservation keeps working instead of failing on permissions.
   - **Dual-mode adaptive single-side reservation**: Via the public XAML diagnostics API, the module acts only on the button row container `TaskbarFrameRepeater` and **never touches alignment (`Stretch`), individual `Taskbar.TaskListButton.MaxWidth`, outer `TaskbarFrame` width (keeping acrylic background full-width and seamless), or registry combine settings (`TaskbarAl` / `TaskbarGlomLevel`)**.
   - **Mode A — Pure Native Centering (default; zero property intervention when non-full, `ΔX=0, ΔW=0`)**: `Margin` and `MaxWidth` on `TaskbarFrameRepeater` stay at `ClearValue` (untouched native state). Whenever the rightmost app button stays clear of the safety line (12px before TM's left edge, or before the clock on taskbars without TM), **no `Margin` or `MaxWidth` is written at all**, so button positions and full-text widths match a clean TM exit pixel-for-pixel.
   - **Mode B — Single-Side Margin Reserve (engaged only when approaching the safety line)**: Only a **single-side `Margin`** is applied (`Margin.Right` for right-side protection, or `Margin.Left` for the left-docked TM branch); `MaxWidth` stays cleared (unbounded) and the container's left edge stays at `0`:
     - Transition band (before native compaction): `TaskbarCollapsibleLayout` arranges full-text labels within the safe boundary without touching TM.
     - Heavy crowding (native compact mode): The Start button goes flush to `x=0` and app buttons fill `[0, safety line]`—about 273px more usable width than the old symmetric `MaxWidth` formula that pinned the left edge at `x=237`, eliminating wasted left-side space and premature text truncation.
   - **Wide hysteresis & native one-shot recovery (no creeping)**: Exiting Mode B back to Mode A requires a 90-DIP (180px at 200% DPI) hysteresis band and confirmation that buttons have left compact spread, preventing boundary ping-pong. Restoring simply performs `ClearValue` (or a fixed single-side `Margin` once); all position and width animations are executed once by Windows' native layout engine with idempotent no-op steady state (never calling setters repeatedly or nudging step by step).
   - **"Background transparent" toggle safe + triple trigger**: Positioning depends only on real-time `tmLeftPx` and tray/clock geometry (never a fragile sampled button baseline). Triggered by input changes (immediate), container `LayoutUpdated` events (coalesced with a 60ms minimum interval), plus a 1-second low-frequency fallback self-check. Event callbacks only post async `PostMessage` via weak references and never mutate XAML properties inline.
   - **Zero UIA calls on the Explorer UI thread (no COM reentrancy/deadlock)**: App button bounds (`QueryAppButtonsBounds`) are queried via UI Automation **only on the background `ReserveWorkerThread`** and published to atomic caches. `ApplyFixedLayoutCore` running on the taskbar UI thread reads only those atomics and never invokes UIA, eliminating synchronous `WM_GETOBJECT` / COM reentrancy stalls or deadlocks while context menus, flyouts, or drag operations hold taskbar locks.
   - **Dedicated UI-thread dispatch & memory safety**: All XAML property mutations are posted asynchronously (`PostMessage`) to a persistent per-taskbar message window (`HWND_MESSAGE`) owned by the target UI thread, with parameters held alive by `std::shared_ptr` and event subscriptions holding weak references (unhooked on the UI thread during `Restore`)—eliminating use-after-free risks. Steady state never enumerates `SnapshotRowItems`, and all spacing constants are defined in DIPs scaled by `DPI / 96`.
   - **Per-monitor independence & left-dock support**: Primary and secondary taskbars (`Shell_TrayWnd` / `Shell_SecondaryTrayWnd`) maintain independent state machines and event tokens; supports the `task_bar_wnd_on_left` left-side protection mirror branch.
   - On normal exit, window close, or forced termination (watchdog timeout), the module unhooks `LayoutUpdated` on the UI thread and calls `ClearValue` on `Margin`, `MaxWidth`, `HorizontalAlignment`, and per-button `MaxWidth` for every touched taskbar. **`dllStatus` becomes `3` (restored) only after cleanup and settlement finish**—never reporting restored while a Margin remains. Restore dispatch is guarded by an atomic `restoreInFlight` flag (with 10s timeout self-heal and destructor settlement fallback) so slow UI frames never cause duplicate queueing or counter leaks. On XAML tree loss (`frameDead`), the module first unhooks the old subscription on the UI thread and resets `eventHookActive` before re-locating and subscribing the new `TaskbarFrameRepeater`, keeping event-driven updates alive after rebuilds.

3. **Direct2D Custom Font Resolution Fix (`TrafficMonitor/TaskBarDlgDrawCommon.cpp`)**:
   In upstream, `CDWriteHelper::SetFont` passes `font.name` directly as the family name to `IDWriteFactory::CreateTextFormat`. For variable fonts or multi-weight single-file fonts, the GDI face name often includes a weight suffix (such as `OPPO Sans 4.0 Medium` or `OPPO Sans 4.0 SemiBold`), whereas the DirectWrite family name is only `OPPO Sans 4.0` and `Medium` is just a named instance at `wght=500`. Consequently, GDI renders the font properly while Direct2D fails to find that "family" and silently falls back to the default font (Microsoft YaHei).
   This fork checks `IDWriteFontCollection::FindFamilyName` before creating the `TextFormat`: if the configured name is already a valid DirectWrite family (true for most standard fonts), the original parameters are used unchanged. Otherwise it calls `IDWriteGdiInterop::CreateFontFromLOGFONT` to resolve the matching `IDWriteFont`, retrieves its family name (verified against `FindFamilyName`) and real `GetWeight()`, and passes them to `CreateTextFormat` (falling back to the original parameters on failure). It uses only built-in Windows COM interfaces—no extra libraries or dependencies—and automatically applies whenever the taskbar window is recreated (e.g. toggling background transparency or switching GDI/D2D).

## Known Limitations

- **Both right-side and left-side docking are supported**: By default TM docks on the right (next to the notification area). When "taskbar window on left" is enabled (`task_bar_wnd_on_left = true` with a center-aligned system taskbar), TM docks on the left and the module automatically switches to its left-side protection branch (left safety line = TM right edge + gap, while also guarding the system tray on the right).
- As long as the taskbar is not full (native buttons fit inside the safety line before TM), button positions and label widths remain 100% native. Only when opening enough windows to physically collide with TrafficMonitor does Windows' native compact layout shorten labels to prevent overlap.

## Contributing & Upstream Credit

- Issues and PRs are welcome in [this repository](https://github.com/decode-bit/TrafficMonitor/issues).
- Full credit and copyright for the original software belong to **zhongyang219** and all upstream contributors. Both the Win11 taskbar detection fallback and the Direct2D custom font resolution fix are small, self-contained compatibility fixes; the native slot reservation is maintained as an independent fork feature. All changes are published solely in this fork (no PRs or issues are filed against upstream).

---

# Original README (Preserved from Upstream zhongyang219/TrafficMonitor)
**[简体中文](./README.md) | English**

[![Badge](https://img.shields.io/badge/link-996.icu-%23FF4D5B.svg?style=flat-square)](https://996.icu/#/en_US)
[![LICENSE](https://img.shields.io/badge/license-Anti%20996-blue.svg?style=flat-square)](https://github.com/996icu/996.ICU/blob/master/LICENSE)
[![GitHub Workflow Status](https://img.shields.io/github/actions/workflow/status/zhongyang219/TrafficMonitor/main.yml?branch=master&label=Release%20CI&logo=github&style=flat-square)](https://github.com/zhongyang219/TrafficMonitor/actions?query=workflow:"Release+CI")
[![GitHub release](https://img.shields.io/github/release/zhongyang219/TrafficMonitor.svg?style=flat-square)](https://github.com/zhongyang219/TrafficMonitor/releases/latest)

<a href="https://hellogithub.com/repository/5ef48af2b2794d4798b17d6539ec7305" target="_blank"><img src="https://api.hellogithub.com/v1/widgets/recommend.svg?rid=5ef48af2b2794d4798b17d6539ec7305&claim_uid=CeVqou2T1dIvfQP" alt="Featured｜HelloGitHub" style="width: 250px; height: 54px;" width="250" height="54" /></a>

# TrafficMonitor Introduction

TrafficMonitor is a network monitoring software with floating window feature for Windows. It displays the current internet speed and CPU and RAM usage. There are also other capabilities like an embedded display in the taksbar, changeable display skins, and historical traffic statistics. 

# Related Links

Please [click here](https://github.com/zhongyang219/TrafficMonitor/releases/latest) to download the latest version of TrafficMonitor. 

Alternate link: Download from [Baidu Netdisk](https://pan.baidu.com/s/15PMt7s-ASpyDwtS__4cUhg). Access code: `ou0m`  

You can find the project page on Gitee by [clicking here](https://gitee.com/zhongyang219/TrafficMonitor)

If you encounter any problems, please [click here](./Help_en-us.md) for frequently asked questions.  

You can also [click here](https://github.com/zhongyang219/TrafficMonitor/actions?query=workflow:"Release+CI") to download the pre-release build version of TrafficMonitor.

For version 1.80 and later, the temperature monitoring function has been added. If the user does not need the temperature monitoring function and encounters problems with version 1.80 or later, it is recommended to download the earlier version without the temperature monitor (Lite version). (You can find the `Lite` version on the Release page.)

TrafficMonitor relies on the Microsoft Visual C++ operrating environment. If an error prompts "Cannot find MSVC*.dll" when the program starts, please click the link below to download and install the Microsoft Visual C++ operating environment.

[Download the latest supported version of Visual C++ Redistributable Package | Microsoft Docs](https://docs.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170)

# Version description

There are two versions of TrafficMonitor, the standard version and the Lite version. The standard version includes all the functions, while the Lite version does not include hardware monitoring functions such as temperature monitoring, GPU usage, and hard disk usage. The standard version requires administrator privilege to run, while the Lite version does not. 

If there is no need to monitor the temperature and other hardware information, it is recommended to use the Lite version.

See below for the functions comparison of the two versions.

| Functions                                     | Standard Version | Lite Version |
| --------------------------------------------- | ---------------- | ------------ |
| Internet speed monitoring                     | ✔                | ✔            |
| CPU and RAM usage monitoring                  | ✔                | ✔            |
| CPU, GPU, hard disk, mother board temperature | ✔                | ❌            |
| CPU frequency monitoring                      | ✔                | ✔            |
| GPU usage monitoring                          | ✔                | ✔            |
| Hard disk usage monitoring                    | ✔                | ✔            |
| Network connection details                    | ✔                | ✔            |
| Plug-in system                                | ✔                | ✔            |
| Change the skin of the main window            | ✔                | ✔            |
| Administrator privilege required              | Yes              | No           |

Note: Since version 1.86, the TrafficMonitor Lite version also provides monitoring functions for GPU and hard disk usage. Compared to the standard version, it only lacks the temperature monitoring function. The temperature monitoring function in subsequent versions of TrafficMonitor will no longer be maintained. TrafficMonitor will no longer provide the standard version but only the Lite version. The temperature monitoring function has been moved to the [Hardware Monitor plugin](https://github.com/zhongyang219/TrafficMonitorPlugins/blob/main/download/plugin_download_en.md#hardware-monitor-plugin). If you need to use the temperature monitoring function, please download the Hardware Monitor plugin.

# Main Features

* Displays current network transmission speed and CPU and RAM usage
* If multiple network adapters are available, users can automatically or manually select networks to connect 
* Display network connection details
* Support embedded display in taskbar
* Support skin change and customizable skins
* Historical traffic statistics
* Hardware information monitoring
* Plug-in system

# Instructions for use

**[Click here](https://github.com/zhongyang219/TrafficMonitor/wiki) to go to the Wiki page to view detailed documentation on TrafficMonitor (Only Available in Chinese).**

# Screenshots

Main Floating Window:  
![](./Screenshots/en_us/main1.png)  
Right-Click Menu:  
![](./Screenshots/en_us/main.png)  
Taskbar Window  

![](./Screenshots/en_us/taskbar.png)  

Colorful Skins:  

![](./Screenshots/skins.PNG)  

Change Skins:  

![](./Screenshots/en_us/selecte_skin.png)  

Options:  

<img src="./Screenshots/en_us/option.jpg" style="zoom:80%;" />  

# How to Use

As the program starts, a floating window showing network speed will appear on the screen. Right click on the floating window to open up the pop-up menu.

TrafficMonitor can display information on the taskbar. However, the default setting for TrafficMonitor shows only the main window (floating window), in order to show embedded display on the taskbar, right click the window and select "Show Taskbar Window" in the pop-up menu.

Users can customize displayed items on the embedded taskbar window. By default, only the network speed is displayed. In order to display CPU and RAM usage, or other informations, please select “Display Settings” in the right-click menu of the taskbar window, and check the items you want to display in the “Display Settings” dialog box, as shown below:

<img src="./Screenshots/en_us/taskbar_item_settings.png" style="zoom:80%;" />

# Customizable Skin
<img src="./Screenshots/en_us/selecte_skin.png" style="zoom:80%;" />

You can select “Other Functions”-“Change Skin” on the right-click menu of the main window or notification area icon to open the interface of changing skin. Users can also download more skins and customize the skins [here](https://github.com/zhongyang219/TrafficMonitorSkin/blob/master/皮肤下载.md) according to their own needs.

Skin files are stored under the `skins` directory within the directory where the app is located. Each skin is stored in its individual folder and the name of the folder is the name of the skin. 

Among the files, `background.bmp` and `background_l.bmp` are background pictures，`skin.ini` is the configuration document for the skin, users can customize text colors, fonts, skin creator, and the size and location of each items etc. 

Since version 1.80, an xml format of skin configuration file `skin.xml` has been added. Without the xml skin configuration document, TrafficMonitor will not be able to display temperature and GUP usage.

Since version 1.85, support for background images in png format has been added, you can use the png format to create skins with transparent backgrounds. The file names of the background image files are `background.png` and `background_l.png`.

Click the link below for detailed instruction on skin making: 

[皮肤制作教程 · zhongyang219/TrafficMonitor Wiki (github.com)](https://github.com/zhongyang219/TrafficMonitor/wiki/皮肤制作教程)

# Configuring Options
<img src="./Screenshots/en_us/option.jpg" style="zoom:80%;" /><br>
Choosing "Options..." in the pop-up menu allows users to access the options configuration. In the dialog box of options configuration, the user can set the text color, text font, background color, net speed unit, and displayed text etc. for the main window and task window separately. 

In "Regular Configurations", users can change the settings on whether the program conducts auto-update and whether the program runs automatically when the computer starts up. Users can also configure when notifications need to be sent. 

For version 1.72 and later, users can configure text colors for each item individually. Check the option to "Designate Colors for Each Items", click the color box on the right of "text colors" to prompt a pop-up dialog box for detailed color configuration where users can designate colors for each items inidividually. 

# Plug-in system

For version 1.82 and later, plug-in system has been added. The plug-in dll must be placed in the "plugins" directory, at the same level directory with "TrafficMonitor.exe". The plug-in should load automatically as the program starts up. Users can view and manage the loaded plugins in the pop-up menu "More Functions"-"Plugin Management".

For instructions on how to develop the plugins for TrafficMonitor, please see [Plugin Development Guide · zhongyang219/TrafficMonitor Wiki (github.com)](https://github.com/zhongyang219/TrafficMonitor/wiki/Plugin-Development-Guide).

To download the TrafficMonitor plugins, please [click here](https://github.com/zhongyang219/TrafficMonitorPlugins/blob/main/download/plugin_download.md).

# About the hardware monitoring function

For version 1.80 or later, the hardware monitoring functions (including temperature, CPU frequency, and GPU usage monitoring) have been added to TrafficMonitor. It relies on the open source library [LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor). If you encounter issues using the temperature monitoring function, please [click here](./Help_en-us.md#13-about-the-temperature-monitoring-of-trafficmonitor). 

It should also be noted that the temperature monitoring function is turned off by default. If users want to use the temperature monitoring function in TrafficMonitor, please go to ["Option Settings"-"General Settings"-"Hardware Monitoring"](https://github.com/zhongyang219/TrafficMonitor/wiki/选项设置#硬件监控) to enable it.

**Note: The hardware monitoring function (including temperature monitoring and GPU usage monitoring) may still have some issues, which might consume more CPU and RAM. According to the feedback from some users, turning on the temperature function causes issues such as program crashing and system crashing, etc. Please consider the above risks before turning on the hardware monitoring function. Otherwise, please do not use the hardware monitoring function.**

# Update log

**[Click here to view the update log.](./UpdateLog/update_log_en-us.md)**

# Disclaimer

The domain `www.trafficmonitor.cn` has **no relation** to the author. TrafficMonitor currently does not have an official website. Any so-called "TrafficMonitor official site" is a pirated website. Please do not visit such sites, and do not download TrafficMonitor through them. TrafficMonitor is provided to users exclusively through the following channels:

* [GitHub page (github.com/zhongyang219/TrafficMonitor)](https://github.com/zhongyang219/TrafficMonitor)  
* [Gitee page (gitee.com/zhongyang219/TrafficMonitor)](https://gitee.com/zhongyang219/TrafficMonitor)  
* [Author's Baidu Netdisk shared link](https://pan.baidu.com/s/15PMt7s-ASpyDwtS__4cUhg) Extraction code: `ou0m`
