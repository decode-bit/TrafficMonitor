#include "stdafx.h"
#include "Win11TaskbarDlg.h"
#include "WindowsSettingHelper.h"

BEGIN_MESSAGE_MAP(CWin11TaskbarDlg, CTaskBarDlg)
    ON_WM_DESTROY()
END_MESSAGE_MAP()

CWin11TaskbarDlg::~CWin11TaskbarDlg()
{
    m_slot_reserve.Release();
    m_avoid_helper.Stop();
}

void CWin11TaskbarDlg::OnDestroy()
{
    // 窗口销毁（含关闭“显示任务栏窗口”、退出主程序）时立即通知还原任务栏边距
    m_slot_reserve.Release();
    CDialogEx::OnDestroy();
}

// 计算原版首选原位的相对 left（每次都根据给定 width 独立计算，绝不使用上次移动后残留的 m_rect.left）
int CWin11TaskbarDlg::CalcOriginClientLeft(int width, const CRect& rcNotifyScr) const
{
    int notify_scr_x = (rcNotifyScr.Width() > 0) ? rcNotifyScr.left : 0;
    if (notify_scr_x == 0)
    {
        if (m_is_secondary_display)
            notify_scr_x = m_rcTaskbar.right - DPI(88);
        else
            notify_scr_x = m_rcTaskbar.right - DPI(theApp.m_taskbar_data.taskbar_right_space_win11);
    }
    int notify_rel = notify_scr_x - m_rcTaskbar.left;

    int client_x{ 0 };
    if (!theApp.m_taskbar_data.tbar_wnd_on_left || !CWindowsSettingHelper::IsTaskbarCenterAlign())
    {
        if (theApp.m_taskbar_data.avoid_overlap_with_widgets && CWindowsSettingHelper::IsTaskbarWidgetsBtnShown() && !CWindowsSettingHelper::IsTaskbarCenterAlign())
            client_x = notify_rel - width + 2 - DPI(theApp.m_taskbar_data.taskbar_left_space_win11);
        else
            client_x = notify_rel - width + 2;
    }
    else
    {
        if (theApp.m_taskbar_data.tbar_wnd_snap)
        {
            client_x = m_rcStart.left - width - 2;
        }
        else
        {
            if (CWindowsSettingHelper::IsTaskbarWidgetsBtnShown())
                client_x = 2 + DPI(theApp.m_taskbar_data.taskbar_left_space_win11);
            else
                client_x = 2;
        }
    }

    client_x += DPI(theApp.m_taskbar_data.window_offset_left);
    return client_x;
}

void CWin11TaskbarDlg::AdjustTaskbarWndPos(bool force_adjust)
{
    ::GetWindowRect(m_hTaskbar, m_rcTaskbar);
    ::GetWindowRect(m_hNotify, m_rcNotify);
    if (m_hStart != nullptr && ::IsWindow(m_hStart))
        ::GetWindowRect(m_hStart, m_rcStart);
    else
        m_rcStart = CRect(m_rcTaskbar.left, m_rcTaskbar.top, m_rcTaskbar.left + 1, m_rcTaskbar.bottom);

    CRect rcNotifyScr{ m_rcNotify };

    m_rcStart.MoveToXY(m_rcStart.left - m_rcTaskbar.left, m_rcStart.top - m_rcTaskbar.top);
    m_rect.right = m_rect.left + m_window_width;
    m_rect.bottom = m_rect.top + m_window_height;
    bool origin_pos_updated = (force_adjust || m_rcNotify.Width() != m_last_notify_width || m_rcStart.left != m_last_start_pos);

    auto applyVerticalClientPos = [&]()
    {
        m_rect.MoveToY((m_rcStart.Height() - m_rect.Height()) / 2 + (m_rcTaskbar.Height() - m_rcStart.Height()) + DPI(theApp.m_taskbar_data.window_offset_top));
        m_rect.right = m_rect.left + m_window_width;
        m_rect.bottom = m_rect.top + m_window_height;
    };

    // 严格保持用户配置的完整显示内容：任何情况下都不精简显示项、不自动隐藏
    if (m_has_effective_item_override)
    {
        m_has_effective_item_override = false;
        CalculateWindowSize();
    }
    m_auto_hidden_by_crowd = false;

    // 仅对主任务栏（非副屏任务栏）且水平放置在顶部/底部时，启用系统级原生区域预留
    HWND hMainTray = ::FindWindow(L"Shell_TrayWnd", nullptr);
    bool canReserve = theApp.m_taskbar_data.auto_avoid_overlap
        && IsTasksbarOnTopOrBottom()
        && m_hTaskbar == hMainTray;

    if (!canReserve)
    {
        int unusedSlotLeft = 0;
        m_slot_reserve.Sync(false, m_window_width, m_hTaskbar, unusedSlotLeft);
        m_has_last_moved_rect = false;
        if (origin_pos_updated || force_adjust)
        {
            m_last_notify_width = m_rcNotify.Width();
            m_last_start_pos = m_rcStart.left;
            int origin_client_left = CalcOriginClientLeft(m_window_width, rcNotifyScr);
            m_rect.MoveToX(origin_client_left);
            applyVerticalClientPos();
            MoveWindow(m_rect);
            m_last_moved_rect = m_rect;
            m_has_last_moved_rect = true;
        }
        return;
    }

    int origin_client_left = CalcOriginClientLeft(m_window_width, rcNotifyScr);
    int origin_screen_left = m_rcTaskbar.left + origin_client_left;
    int target_screen_left = origin_screen_left;

    int slotLeftScreen = 0;
    bool slotReady = m_slot_reserve.Sync(true, m_window_width, m_hTaskbar, slotLeftScreen);
    if (slotReady)
    {
        // 预留槽位已由 explorer 内的 XAML 模块锁定，窗口精确固定在槽内，两侧各留 4px 安全间距
        target_screen_left = slotLeftScreen;
    }

    m_rect.MoveToX(target_screen_left - m_rcTaskbar.left);
    applyVerticalClientPos();

    if (force_adjust || origin_pos_updated || !m_has_last_moved_rect
        || m_last_moved_rect.left != m_rect.left || m_last_moved_rect.Width() != m_rect.Width()
        || m_last_moved_rect.top != m_rect.top || m_last_moved_rect.Height() != m_rect.Height())
    {
        MoveWindow(m_rect);
        m_last_moved_rect = m_rect;
        m_has_last_moved_rect = true;
    }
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
