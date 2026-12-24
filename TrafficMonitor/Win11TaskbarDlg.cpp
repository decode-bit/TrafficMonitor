#include "stdafx.h"
#include "Win11TaskbarDlg.h"
#include "WindowsSettingHelper.h"
#include <vector>
#include <set>

namespace
{
    void UiDiagLog(const std::wstring& msg)
    {
        wchar_t tempDir[MAX_PATH]{};
        std::wstring path = L"C:\\ProgramData\\tm_avoid_diag.log";
        if (::GetTempPathW(MAX_PATH, tempDir) > 0)
            path = std::wstring(tempDir) + L"tm_avoid_diag.log";
        HANDLE hf = ::CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE)
            return;
        wchar_t line[2048]{};
        swprintf_s(line, _countof(line), L"[%llu][pid=%lu tid=%lu][UI] %s\r\n",
            ::GetTickCount64(), ::GetCurrentProcessId(), ::GetCurrentThreadId(), msg.c_str());
        int u8len = ::WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
        if (u8len > 0)
        {
            std::string u8(u8len, '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, line, -1, u8.data(), u8len, nullptr, nullptr);
            DWORD written{ 0 };
            ::WriteFile(hf, u8.data(), static_cast<DWORD>(u8len - 1), &written, nullptr);
        }
        ::CloseHandle(hf);
    }
}

CWin11TaskbarDlg::~CWin11TaskbarDlg()
{
    m_avoid_helper.Stop();
}

// 计算原版首选原位的客户区 left（每次都根据给定 width 独立计算，绝不使用上次移动后残留的 m_rect.left）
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

    // 关闭自动避让（或非常规竖直任务栏）：恢复用户原配置显示，完全走原版逻辑
    if (!theApp.m_taskbar_data.auto_avoid_overlap || !IsTasksbarOnTopOrBottom())
    {
        m_avoid_helper.ResetState();
        m_has_last_moved_rect = false;
        if (m_has_effective_item_override)
        {
            m_has_effective_item_override = false;
            CalculateWindowSize();
        }
        if (m_auto_hidden_by_crowd)
        {
            ShowWindow(SW_SHOWNOACTIVATE);
            m_auto_hidden_by_crowd = false;
            origin_pos_updated = true;
        }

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

    // ================= 开启智能避让：绝不遮挡任务栏图标和其他窗口 =================
    POINT ptOrg{ m_rcTaskbar.left, m_rcTaskbar.top };
    HWND hParent = ::GetParent(m_hWnd);
    if (hParent != nullptr)
        ::ClientToScreen(hParent, &ptOrg);

    int bound_screen_left = m_rcTaskbar.left + DPI(2);
    int bound_screen_right = (rcNotifyScr.Width() > 0) ? (rcNotifyScr.left + DPI(2)) : (m_rcTaskbar.right - DPI(theApp.m_taskbar_data.taskbar_right_space_win11));
    if (bound_screen_right <= bound_screen_left + DPI(20))
        bound_screen_right = m_rcTaskbar.right - DPI(200);

    CRect rcCurScr{};
    ::GetWindowRect(m_hWnd, &rcCurScr);
    int cur_screen_left = rcCurScr.left;

    DisplayItemSet origSet = theApp.m_taskbar_data.display_item;
    if (origSet.IsEmpty())
        origSet.Add(TDI_UP);

    std::vector<DisplayItemSet> cands;
    cands.push_back(origSet);

    // 拥挤模式 0：自动精简内容以塞进空位（仅在没有启用插件显示项时进行）
    if (theApp.m_taskbar_data.auto_avoid_crowded_mode == 0 && theApp.m_taskbar_data.plugin_display_item.data().empty())
    {
        std::vector<DisplayItem> orderedChecked;
        auto itemOrder = theApp.m_taskbar_data.item_order.GetAllDisplayItemsWithOrder();
        for (const auto& item : itemOrder)
        {
            if (!item.IsPlugin() && origSet.Contains(item.ItemType()))
                orderedChecked.push_back(item.ItemType());
        }
        if (orderedChecked.empty())
        {
            const DisplayItem fallbackOrder[] = { TDI_DOWN, TDI_UP, TDI_CPU, TDI_MEMORY };
            for (DisplayItem t : fallbackOrder)
                if (origSet.Contains(t)) orderedChecked.push_back(t);
        }

        std::set<int> seenKeys;
        seenKeys.insert(origSet.ToInt());

        auto tryAddCand = [&](const DisplayItemSet& s)
        {
            if (!s.IsEmpty() && seenKeys.find(s.ToInt()) == seenKeys.end())
            {
                seenKeys.insert(s.ToInt());
                cands.push_back(s);
            }
        };

        DisplayItemSet netSet;
        for (DisplayItem t : orderedChecked)
        {
            if (t == TDI_UP || t == TDI_DOWN || t == TDI_TOTAL_SPEED)
                netSet.Add(t);
        }
        tryAddCand(netSet);

        for (int pass = 0; pass < 2; ++pass)
        {
            for (DisplayItem t : orderedChecked)
            {
                bool isNet = (t == TDI_UP || t == TDI_DOWN || t == TDI_TOTAL_SPEED);
                if ((pass == 0 && isNet) || (pass == 1 && !isNet))
                    tryAddCand(DisplayItemSet{ t });
            }
        }
    }

    static ULONGLONG s_lastDiagTick = 0;
    std::wstring diagSummary = L"cands=" + std::to_wstring(cands.size()) + L" origW=" + std::to_wstring(m_window_width)
        + L" curL=" + std::to_wstring(cur_screen_left) + L" bound=[" + std::to_wstring(bound_screen_left) + L"," + std::to_wstring(bound_screen_right) + L"] crowdMode=" + std::to_wstring(theApp.m_taskbar_data.auto_avoid_crowded_mode);

    for (const auto& cand : cands)
    {
        int candKey = cand.ToInt();
        bool needOverride = (candKey != origSet.ToInt());
        bool curOverride = m_has_effective_item_override;
        int curOverrideKey = m_effective_display_item.ToInt();
        if (curOverride != needOverride || (needOverride && curOverrideKey != candKey))
        {
            m_has_effective_item_override = needOverride;
            m_effective_display_item = cand;
            CalculateWindowSize();
        }

        int origin_client_left = CalcOriginClientLeft(m_window_width, rcNotifyScr);
        int origin_screen_left = origin_client_left + ptOrg.x;

        bool hasPlace{ false };
        int target_screen_left = m_avoid_helper.Compute(origin_screen_left, m_window_width,
            bound_screen_left, bound_screen_right, theApp.m_taskbar_data.auto_avoid_scope, 2,
            cur_screen_left, hasPlace);

        diagSummary += L" | cand=" + std::to_wstring(candKey) + L" w=" + std::to_wstring(m_window_width)
            + L" hp=" + (hasPlace ? L"1" : L"0") + L" tgt=" + std::to_wstring(target_screen_left);

        if (hasPlace)
        {
            bool justRestored = m_auto_hidden_by_crowd;
            if (m_auto_hidden_by_crowd)
            {
                ShowWindow(SW_SHOWNOACTIVATE);
                m_auto_hidden_by_crowd = false;
            }

            applyVerticalClientPos();
            m_rect.MoveToX(target_screen_left - ptOrg.x);
            m_rect.right = m_rect.left + m_window_width;

            if (force_adjust || justRestored || origin_pos_updated || !m_has_last_moved_rect
                || m_last_moved_rect.left != m_rect.left || m_last_moved_rect.Width() != m_rect.Width()
                || m_last_moved_rect.top != m_rect.top || m_last_moved_rect.Height() != m_rect.Height())
            {
                HWND hp = ::GetParent(m_hWnd);
                wchar_t hpCls[64]{};
                ::GetClassNameW(hp, hpCls, 64);
                POINT pt00{ 0, 0 };
                ::ClientToScreen(hp, &pt00);
                CRect rcBefore{};
                ::GetWindowRect(m_hWnd, &rcBefore);
                CRect rectToMove = m_rect;
                MoveWindow(m_rect);
                CRect rcAfter{};
                ::GetWindowRect(m_hWnd, &rcAfter);
                UiDiagLog(L"MoveWindow exec: hParent=" + std::to_wstring(reinterpret_cast<UINT_PTR>(hp))
                    + L" hpCls=" + hpCls + L" parentClientOrgScrX=" + std::to_wstring(pt00.x)
                    + L" m_hTaskbarL=" + std::to_wstring(m_rcTaskbar.left) + L" ptOrg.x=" + std::to_wstring(ptOrg.x)
                    + L" tgtScrL=" + std::to_wstring(target_screen_left) + L" style=0x" + std::to_wstring(::GetWindowLong(m_hWnd, GWL_STYLE))
                    + L" cannotInsert=" + std::to_wstring(m_connot_insert_to_task_bar ? 1 : 0)
                    + L" beforeScrL=" + std::to_wstring(rcBefore.left) + L" passClientL=" + std::to_wstring(rectToMove.left)
                    + L" afterScrL=" + std::to_wstring(rcAfter.left));
                m_last_moved_rect = m_rect;
                m_has_last_moved_rect = true;
            }
            Invalidate(FALSE);
            if (force_adjust || ::GetTickCount64() - s_lastDiagTick > 1000)
            {
                s_lastDiagTick = ::GetTickCount64();
                UiDiagLog(diagSummary + L" -> ACCEPTED");
            }
            return;
        }
    }

    if (force_adjust || ::GetTickCount64() - s_lastDiagTick > 1000)
    {
        s_lastDiagTick = ::GetTickCount64();
        UiDiagLog(diagSummary + L" -> ALL_FAILED_HIDE");
    }

    // 所有候选都放不下：恢复配置干净状态并暂时隐藏窗口，绝不在任何按钮上重叠显示
    if (m_has_effective_item_override)
    {
        m_has_effective_item_override = false;
        CalculateWindowSize();
    }
    if (::IsWindowVisible(m_hWnd) || !m_auto_hidden_by_crowd)
    {
        ShowWindow(SW_HIDE);
        m_auto_hidden_by_crowd = true;
    }
    m_avoid_helper.ResetState();
    m_has_last_moved_rect = false;
}

void CWin11TaskbarDlg::InitTaskbarWnd()
{
    m_hNotify = ::FindWindowEx(m_hTaskbar, 0, L"TrayNotifyWnd", NULL);
    m_hStart = ::FindWindowEx(m_hTaskbar, nullptr, L"Start", NULL);
    ::GetWindowRect(m_hNotify, m_rcNotify);
    UiDiagLog(L"InitTaskbarWnd called! m_hTaskbar=" + std::to_wstring(reinterpret_cast<UINT_PTR>(m_hTaskbar))
        + L" m_hWnd=" + std::to_wstring(reinterpret_cast<UINT_PTR>(GetSafeHwnd()))
        + L" m_hNotify=" + std::to_wstring(reinterpret_cast<UINT_PTR>(m_hNotify)));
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