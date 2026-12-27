#pragma once
#include <Windows.h>
#include <string>

// 与 TrafficMonitor.exe 同目录下的 TMTaskbarReserve.dll 配套的共享内存通信与加载协调封装。
// 加载方式：由本外部进程直接调用系统导出 InitializeXamlDiagnosticsEx 注入 TAP，不使用 CreateRemoteThread。
// 工作原理（纯原生槽位预留，不精简、不隐藏、不改系统任务栏合并设置、不剪任务栏背景）：
//  1. TM 任务栏窗口仍按官方原版逻辑紧贴系统通知区左侧摆放；
//  2. 本协调器把 TM 窗口的真实屏幕左边界与宽度通过共享内存传给 explorer 内的模块，
//     由模块收住内部按钮排布区（TaskbarFrameRepeater）的右边界，让按钮群始终排在 TM 左侧；
//  3. 关闭任务栏窗口、关闭开关或退出主程序时主动通知撤除；若被强杀或崩溃，模块靠进程句柄与心跳超时自动还原。
class CWin11SlotReserve
{
public:
    CWin11SlotReserve() = default;
    ~CWin11SlotReserve();

    // 每次任务栏位置调整周期调用（UI 线程安全，不阻塞）
    // useOverrideLeft=true 时改为上报固定锚点左边缘 overrideLeftPx（防止左侧贴靠图标模式下 TM 与开始按钮正反馈振荡）
    void Sync(bool enable, HWND hwndTmWnd, HWND hTaskbarShell, bool tmOnLeft = false, bool useOverrideLeft = false, int overrideLeftPx = 0);

    // 主动关闭预留并等待模块还原（幂等，可多次调用）
    void Release();

    // 原地重建窗口或关闭窗口时分离：不写 enabled=0、不中断模块预留；
    // 若随后重建会立即重新 Sync（预留全程生效零弹跳），若确实不再使用则由模块心跳超时自动干净还原。
    void Detach();

    // 读取模块通过 UIA 上报的目标任务栏「开始」按钮当前真实屏幕左边缘（用于左侧「靠近图标」模式精确对齐 Translation 后的位置）
    int GetStartLeftScreen() const;

    // 原生 XAML ToolTip 状态与更新（由 explorer.exe 渲染，自动与 Win11 系统托盘提示保持 100% 同源）
    bool IsNativeTooltipReady() const;
    void UpdateNativeTooltip(bool visible, const std::wstring& text, const RECT& anchorRect);

private:
    bool EnsureSharedMem();
    bool CheckDllAliveAndMaybeInject(DWORD trayPid);

    void* m_pView{ nullptr };
    HANDLE m_hMap{ nullptr };
    HANDLE m_hWakeEvent{ nullptr };
    bool m_wasEnabled{ false };
    bool m_hasValidSlot{ false };   //是否已向模块写入过合法的 TM 屏幕槽位坐标
    LONG m_lastDllHb{ -1 };
    LONG m_lastHandledRefreshReq{ 0 };
    ULONGLONG m_lastDllHbTick{ 0 };
    ULONGLONG m_lastHbWriteTick{ 0 };
    ULONGLONG m_lastInjectTick{ 0 };
};