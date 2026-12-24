#include "stdafx.h"
#include "Win11TaskbarDlg.h"
#include "WindowsSettingHelper.h"

CWin11TaskbarDlg::~CWin11TaskbarDlg()
{
    m_avoid_helper.Stop();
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

    // 与原版一致的相对坐标（用于 m_rcStart 及垂直偏移）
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

    // 严格保持用户配置的完整显示内容与可见状态：任何情况下都不精简显示项、不自动隐藏
    if (m_has_effective_item_override)
    {
        m_has_effective_item_override = false;
        CalculateWindowSize();
    }
    m_auto_hidden_by_crowd = false;

    // 关闭自动避让（或非常规竖直任务栏）：完全走原版原位逻辑
    if (!theApp.m_taskbar_data.auto_avoid_overlap || !IsTasksbarOnTopOrBottom())
    {
        m_avoid_helper.ResetState();
        m_has_last_moved_rect = false;

        if (origin_pos_updated)
        {
            m_last_notify_width = m_rcNotify.Width();
            m_last_start_pos = m_rcStart.left;
            int origin_client_left = CalcOriginClientLeft(m_window_width, rcNotifyScr);
            m_rect.MoveToX(origin_client_left);
            applyVerticalClientPos();
            MoveWindow(m_rect);
        }
        return;
    }

    // ================= 开启自动避让：完整尺寸寻找无重叠空位，绝不砍内容、绝不隐藏 =================
    int bound_screen_left = m_rcTaskbar.left + 2;
    int bound_screen_right = (rcNotifyScr.Width() > 0) ? (rcNotifyScr.left - 2) : (m_rcTaskbar.right - DPI(theApp.m_taskbar_data.taskbar_right_space_win11));
    if (bound_screen_right <= bound_screen_left + 20)
        bound_screen_right = m_rcTaskbar.right - DPI(200);

    CRect rcCurScr{};
    ::GetWindowRect(m_hWnd, &rcCurScr);
    int cur_screen_left = rcCurScr.left;

    int origin_client_left = CalcOriginClientLeft(m_window_width, rcNotifyScr);
    int origin_screen_left = m_rcTaskbar.left + origin_client_left;

    bool hasPlace{ false };
    int target_screen_left = m_avoid_helper.Compute(origin_screen_left, m_window_width,
        bound_screen_left, bound_screen_right, theApp.m_taskbar_data.auto_avoid_scope, 2,
        cur_screen_left, hasPlace);

    // hasPlace 为 true：移动到完整尺寸下无重叠的空位（或满足条件的原位）。
    // hasPlace 为 false：暂时放不下也绝不精简、绝不隐藏，保持完整尺寸放在用户首选原位，等待空位腾出后立即避让。
    if (!hasPlace)
        target_screen_left = origin_screen_left;

    applyVerticalClientPos();
    m_rect.MoveToX(target_screen_left - m_rcTaskbar.left);
    m_rect.right = m_rect.left + m_window_width;

    if (force_adjust || origin_pos_updated || !m_has_last_moved_rect
        || m_last_moved_rect.left != m_rect.left || m_last_moved_rect.Width() != m_rect.Width()
        || m_last_moved_rect.top != m_rect.top || m_last_moved_rect.Height() != m_rect.Height())
    {
        MoveWindow(m_rect);
        m_last_moved_rect = m_rect;
        m_has_last_moved_rect = true;
    }
    Invalidate(FALSE);
}

void CWin11TaskbarDlg::InitTaskbarWnd()
{
    m_hNotify = ::FindWindowEx(m_hTaskbar, 0, L"TrayNotifyWnd", NULL);
    m_hStart = ::FindWindowEx(m_hTaskbar, nullptr, L"Start", NULL);
    ::GetWindowRect(m_hNotify, m_rcNotify);
    m_avoid_helper.Start(m_hTaskbar, GetSafeHwnd());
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