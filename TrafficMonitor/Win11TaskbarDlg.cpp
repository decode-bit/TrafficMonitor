#include "stdafx.h"
#include "Win11TaskbarDlg.h"
#include "WindowsSettingHelper.h"
#include <cmath>
#include <oleauto.h>
#include <UIAutomation.h>

#pragma comment(lib, "UIAutomationCore.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

namespace
{
    // 通过系统自带 UI Automation 查询目标任务栏右侧「时钟」按钮的真实屏幕左边缘。
    // 副屏没有 TrayNotifyWnd，写死固定宽度会压进双行中文时钟；这里直接按真实时钟控件位置避让。
    int QueryClockLeftScreenViaUia(HWND hTaskbar, const CRect& rcTaskbar)
    {
        if (!hTaskbar || !::IsWindow(hTaskbar))
            return 0;

        int bestLeft = 0;
        HRESULT hrInit = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool needUninit = (hrInit == S_OK || hrInit == S_FALSE);

        IUIAutomation* pUia = nullptr;
        IUIAutomationElement* pTrayEl = nullptr;
        IUIAutomationCondition* pCond = nullptr;
        IUIAutomationElementArray* pAll = nullptr;
        VARIANT vtClass;
        ::VariantInit(&vtClass);

        if (SUCCEEDED(::CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pUia))) && pUia)
        {
            if (SUCCEEDED(pUia->ElementFromHandle(hTaskbar, &pTrayEl)) && pTrayEl)
            {
                vtClass.vt = VT_BSTR;
                vtClass.bstrVal = ::SysAllocString(L"SystemTray.OmniButton");
                if (SUCCEEDED(pUia->CreatePropertyCondition(UIA_ClassNamePropertyId, vtClass, &pCond)) && pCond)
                {
                    if (SUCCEEDED(pTrayEl->FindAll(TreeScope_Descendants, pCond, &pAll)) && pAll)
                    {
                        int len = 0;
                        if (SUCCEEDED(pAll->get_Length(&len)))
                        {
                            long midX = rcTaskbar.left + rcTaskbar.Width() / 2;
                            for (int i = 0; i < len; ++i)
                            {
                                IUIAutomationElement* pEl = nullptr;
                                if (SUCCEEDED(pAll->GetElement(i, &pEl)) && pEl)
                                {
                                    CONTROLTYPEID ct = 0;
                                    RECT rc{};
                                    pEl->get_CurrentControlType(&ct);
                                    pEl->get_CurrentBoundingRectangle(&rc);
                                    if (ct == UIA_ButtonControlTypeId && (rc.right - rc.left) >= 60 && rc.left > midX)
                                    {
                                        if (bestLeft == 0 || rc.left < bestLeft)
                                            bestLeft = rc.left;
                                    }
                                    pEl->Release();
                                }
                            }
                        }
                    }
                }
            }
        }

        if (pAll) pAll->Release();
        if (pCond) pCond->Release();
        if (pTrayEl) pTrayEl->Release();
        if (pUia) pUia->Release();
        ::VariantClear(&vtClass);
        if (needUninit)
            ::CoUninitialize();

        return bestLeft;
    }

    int GetClockLeftScreenCached(HWND hTaskbar, const CRect& rcTaskbar, bool forceRefresh)
    {
        static ULONGLONG s_lastTick = 0;
        static HWND s_cachedTray = nullptr;
        static int s_cachedLeft = 0;

        ULONGLONG now = ::GetTickCount64();
        if (!forceRefresh && s_cachedTray == hTaskbar && s_cachedLeft > 0 && (now - s_lastTick) < 1500)
            return s_cachedLeft;

        int v = QueryClockLeftScreenViaUia(hTaskbar, rcTaskbar);
        if (s_cachedTray != hTaskbar)
        {
            s_cachedTray = hTaskbar;
            s_cachedLeft = 0;
        }
        if (v > 0)
            s_cachedLeft = v;
        s_lastTick = now;
        return s_cachedLeft;
    }
}

CWin11TaskbarDlg::~CWin11TaskbarDlg()
{
    // 原地重建（如切换背景透明）时只分离、不释放预留，避免按钮先还原弹开再收回；
    // 真正关闭窗口或退出时，模块会在 2 秒心跳超时后自动执行一次性干净还原。
    m_slotReserve.Detach();
}

void CWin11TaskbarDlg::AdjustTaskbarWndPos(bool force_adjust)
{
    // 句柄有效性自检：explorer 重启或窗口重建后若原句柄失效，主动重新定位目标任务栏
    if (m_hTaskbar == nullptr || !::IsWindow(m_hTaskbar))
        m_hTaskbar = FindTaskbarHandle(m_is_secondary_display);
    if (m_hTaskbar == nullptr || !::IsWindow(m_hTaskbar))
        return;

    ::GetWindowRect(m_hTaskbar, m_rcTaskbar);

    if (m_hNotify == nullptr || !::IsWindow(m_hNotify))
        m_hNotify = ::FindWindowExW(m_hTaskbar, nullptr, L"TrayNotifyWnd", nullptr);
    if (m_hStart == nullptr || !::IsWindow(m_hStart))
        m_hStart = ::FindWindowExW(m_hTaskbar, nullptr, L"Start", nullptr);

    if (m_hNotify && ::GetWindowRect(m_hNotify, m_rcNotify)) {}
    else m_rcNotify.SetRectEmpty();

    CRect rcStartScreen;
    if (m_hStart && ::GetWindowRect(m_hStart, rcStartScreen)) m_rcStart = rcStartScreen;
    else m_rcStart.SetRectEmpty();
    m_rcStart.MoveToXY(m_rcStart.left - m_rcTaskbar.left, m_rcStart.top - m_rcTaskbar.top);

    UINT taskbarDpi = ::GetDpiForWindow(m_hTaskbar);
    if (taskbarDpi == 0) taskbarDpi = 96;
    auto dpiOnTaskbar = [taskbarDpi](int px) -> int { return ::MulDiv(px, static_cast<int>(taskbarDpi), 96); };

    bool onLeftMode = theApp.m_taskbar_data.tbar_wnd_on_left && CWindowsSettingHelper::IsTaskbarCenterAlign();
    int minRelLeft = CWindowsSettingHelper::IsTaskbarWidgetsBtnShown()
        ? (2 + dpiOnTaskbar(theApp.m_taskbar_data.taskbar_left_space_win11))
        : 2;
    int anchorScreenLeft = m_rcTaskbar.left + minRelLeft + dpiOnTaskbar(theApp.m_taskbar_data.window_offset_left);

    // 先用【屏幕绝对坐标】计算目标位置，再按实时父子关系换算成 MoveWindow 所需的参数。
    // 这样彻底杜绝把屏幕绝对坐标与相对父窗口坐标混用（例如主副屏左上角偏移不为 0 时的错位）。
    int screenLeft = 0;
    if (!onLeftMode)
    {
        if (!m_is_secondary_display)
        {
            // 主屏：维持原版紧贴通知区左侧的位置，分毫不改已验收的主屏视觉位置
            int notifyScreenLeft = (m_rcNotify.Width() > 0) ? m_rcNotify.left : 0;
            if (notifyScreenLeft <= m_rcTaskbar.left + 100 || notifyScreenLeft > m_rcTaskbar.right)
                notifyScreenLeft = m_rcTaskbar.right - dpiOnTaskbar(theApp.m_taskbar_data.taskbar_right_space_win11);

            if (theApp.m_taskbar_data.avoid_overlap_with_widgets && CWindowsSettingHelper::IsTaskbarWidgetsBtnShown() && !CWindowsSettingHelper::IsTaskbarCenterAlign())
                screenLeft = notifyScreenLeft - m_window_width + 2 - dpiOnTaskbar(theApp.m_taskbar_data.taskbar_left_space_win11);
            else
                screenLeft = notifyScreenLeft - m_window_width + 2;
        }
        else
        {
            // 副屏：按副屏时钟按钮的真实左边界停靠，并在 TM 与时钟之间留出清晰间距，不再贴住日期
            int clockScreenLeft = GetClockLeftScreenCached(m_hTaskbar, m_rcTaskbar, force_adjust);
            if (clockScreenLeft <= m_rcTaskbar.left + m_rcTaskbar.Width() / 3 || clockScreenLeft > m_rcTaskbar.right)
                clockScreenLeft = m_rcTaskbar.right - dpiOnTaskbar(128);

            int gapPx = dpiOnTaskbar(8);   // 200% 缩放留 16px，100% 缩放留 8px
            screenLeft = clockScreenLeft - gapPx - m_window_width;
        }
        screenLeft += dpiOnTaskbar(theApp.m_taskbar_data.window_offset_left);
    }
    else
    {
        int relLeft = minRelLeft;
        if (theApp.m_taskbar_data.tbar_wnd_snap)
        {
            int startScreenLeft = m_slotReserve.GetStartLeftScreen();
            if (startScreenLeft <= m_rcTaskbar.left || startScreenLeft >= m_rcTaskbar.right)
                startScreenLeft = (m_rcStart.Width() > 0) ? (m_rcTaskbar.left + m_rcStart.left) : 0;
            if (startScreenLeft > 0)
            {
                relLeft = (startScreenLeft - m_rcTaskbar.left) - m_window_width - dpiOnTaskbar(8);
                if (relLeft < minRelLeft)
                    relLeft = minRelLeft;
            }
        }
        screenLeft = m_rcTaskbar.left + relLeft + dpiOnTaskbar(theApp.m_taskbar_data.window_offset_left);
    }

    int screenTop = m_rcTaskbar.top + (m_rcTaskbar.Height() - m_window_height) / 2 + dpiOnTaskbar(theApp.m_taskbar_data.window_offset_top);
    if (m_rcTaskbar.Height() > m_window_height)
    {
        if (screenTop < m_rcTaskbar.top) screenTop = m_rcTaskbar.top;
        if (screenTop + m_window_height > m_rcTaskbar.bottom) screenTop = m_rcTaskbar.bottom - m_window_height;
    }

    // 维护 m_rect 为「相对目标任务栏左上角的偏移」语义，供基类绘制与鼠标命中判断使用
    m_rect.SetRect(screenLeft - m_rcTaskbar.left, screenTop - m_rcTaskbar.top,
                   screenLeft - m_rcTaskbar.left + m_window_width, screenTop - m_rcTaskbar.top + m_window_height);

    // 实时检查窗口是否挂在目标任务栏下（不能只信 OnInitDialog 里一次 SetParent 的返回值）
    HWND gaParent = ::GetAncestor(m_hWnd, GA_PARENT);
    if (gaParent != m_hTaskbar)
    {
        ::SetParent(m_hWnd, m_hTaskbar);
        gaParent = ::GetAncestor(m_hWnd, GA_PARENT);
    }
    m_connot_insert_to_task_bar = (gaParent != m_hTaskbar);

    CRect curScreen{};
    ::GetWindowRect(m_hWnd, &curScreen);
    bool posMismatch = force_adjust || std::abs(curScreen.left - screenLeft) > 2
        || std::abs(curScreen.top - screenTop) > 2
        || curScreen.Width() != m_window_width || curScreen.Height() != m_window_height;

    // 每 100ms 自检一次实际屏幕位置，一旦偏移超出 2px 立即按父窗口客户区原点精确换算拉回
    if (posMismatch)
    {
        int mvX = screenLeft, mvY = screenTop;
        if (gaParent == m_hTaskbar)
        {
            POINT origin{ 0, 0 };
            ::ClientToScreen(m_hTaskbar, &origin);
            mvX = screenLeft - origin.x;
            mvY = screenTop - origin.y;
        }
        ::MoveWindow(m_hWnd, mvX, mvY, m_window_width, m_window_height, TRUE);
        if (gaParent != m_hTaskbar)
            ::SetWindowPos(m_hWnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    m_last_notify_width = m_rcNotify.Width();
    m_last_start_pos = m_rcStart.left;

    // 原生槽位预留：通知模块按 TM 实际停靠侧保护任务栏排布，不修改系统任务栏合并设置、不精简也不隐藏本窗口内容。
    // win11_slot_reserve 已接入项目原生 LoadConfig / SaveConfig（theApp.m_config_path，兼容便携模式与 AppData 模式）。
    // onLeftMode（TM 停靠在任务栏左侧）同样走预留模块，由模块内部的左对齐分支计算保护红线。
    bool slotReserveEnable = theApp.m_cfg_data.win11_slot_reserve;
    // 左侧贴靠「开始」图标时，改为向模块上报与开始按钮无关的固定左锚点，切断 TM 追随 Start 导致的正反馈振荡
    bool useAnchorSlot = onLeftMode && theApp.m_taskbar_data.tbar_wnd_snap;
    m_slotReserve.Sync(slotReserveEnable, m_hWnd, m_hTaskbar, onLeftMode, useAnchorSlot, anchorScreenLeft);
}

void CWin11TaskbarDlg::InitTaskbarWnd()
{
    m_hNotify = ::FindWindowEx(m_hTaskbar, 0, L"TrayNotifyWnd", NULL);
    m_hStart = ::FindWindowEx(m_hTaskbar, nullptr, L"Start", NULL);
    ::GetWindowRect(m_hNotify, m_rcNotify);
}

void CWin11TaskbarDlg::ResetTaskbarPos()
{
}

HWND CWin11TaskbarDlg::GetParentHwnd()
{
    return m_hTaskbar;
}

void CWin11TaskbarDlg::CheckTaskbarOnTopOrBottom()
{
    m_taskbar_on_top_or_bottom = true;
}
