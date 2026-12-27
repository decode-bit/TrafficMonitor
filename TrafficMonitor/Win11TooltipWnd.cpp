#include "stdafx.h"
#include "Win11TooltipWnd.h"
#include "WindowsSettingHelper.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
    const wchar_t kTooltipClassName[] = L"TMWin11TooltipWnd";

    constexpr UINT_PTR TIMER_SHOW_DELAY = 1;
    constexpr UINT_PTR TIMER_FADE = 2;
    constexpr UINT_PTR TIMER_WATCHDOG = 3;

    constexpr UINT kShowDelayMs = 300;
    constexpr UINT kFadeStepMs = 16;
    constexpr double kFadeDurationMs = 110.0;
    constexpr UINT kWatchdogMs = 120;

    constexpr DWORD DWMWA_USE_IMMERSIVE_DARK_MODE_VAL = 20;
    constexpr DWORD DWMWA_WINDOW_CORNER_PREFERENCE_VAL = 33;
    constexpr DWORD DWMWA_BORDER_COLOR_VAL = 34;
    constexpr DWORD DWMWCP_ROUND_VAL = 2;

    using PFN_DwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);

    PFN_DwmSetWindowAttribute GetDwmSetWindowAttribute()
    {
        static bool s_loaded = false;
        static PFN_DwmSetWindowAttribute s_fn = nullptr;
        if (!s_loaded)
        {
            s_loaded = true;
            HMODULE hDwm = ::LoadLibraryW(L"dwmapi.dll");
            if (hDwm)
                s_fn = reinterpret_cast<PFN_DwmSetWindowAttribute>(::GetProcAddress(hDwm, "DwmSetWindowAttribute"));
        }
        return s_fn;
    }

    int ScaleDip(int dip, UINT dpi)
    {
        return ::MulDiv(dip, static_cast<int>(dpi > 0 ? dpi : 96), 96);
    }

    bool IsCursorOverAnchor(HWND hAnchor)
    {
        if (!hAnchor || !::IsWindow(hAnchor) || !::IsWindowVisible(hAnchor))
            return false;
        POINT pt{};
        if (!::GetCursorPos(&pt))
            return false;
        RECT rc{};
        if (!::GetWindowRect(hAnchor, &rc))
            return false;
        ::InflateRect(&rc, 2, 2);
        return ::PtInRect(&rc, pt) != FALSE;
    }
}

CWin11TooltipWnd::~CWin11TooltipWnd()
{
    Destroy();
}

void CWin11TooltipWnd::OnAnchorMouseMove(HWND hAnchor, HWND hTaskbar, UINT dpi, const std::wstring& text)
{
    m_hAnchor = hAnchor;
    m_hTaskbar = hTaskbar;
    m_dpi = (dpi > 0) ? dpi : 96;

    if (text != m_text)
    {
        m_text = text;
        SplitLines();
    }

    if (m_visible || m_pendingShow)
        return;

    if (m_lines.empty())
        return;

    if (!EnsureWindowCreated())
        return;

    m_pendingShow = true;
    ::SetTimer(m_hWnd, TIMER_SHOW_DELAY, kShowDelayMs, nullptr);
}

void CWin11TooltipWnd::UpdateText(const std::wstring& text, HWND hAnchor, HWND hTaskbar, UINT dpi)
{
    m_hAnchor = hAnchor;
    m_hTaskbar = hTaskbar;
    UINT newDpi = (dpi > 0) ? dpi : 96;
    bool dpiChanged = (newDpi != m_dpi);
    m_dpi = newDpi;

    bool textChanged = (text != m_text);
    if (!textChanged && !dpiChanged)
        return;

    if (textChanged)
    {
        m_text = text;
        SplitLines();
    }

    if (!m_visible || !m_hWnd || !::IsWindow(m_hWnd))
        return;

    if (m_lines.empty())
    {
        Hide();
        return;
    }

    CWindowsSettingHelper::CheckWindows10LightTheme();
    bool newLight = CWindowsSettingHelper::IsWindows10LightTheme();
    if (newLight != m_lightTheme)
    {
        m_lightTheme = newLight;
        m_targetAlpha = m_lightTheme ? 248 : 245;
        ApplyDwmAttributes();
        if (m_curAlpha > 0)
        {
            m_curAlpha = m_targetAlpha;
            ::SetLayeredWindowAttributes(m_hWnd, 0, m_curAlpha, LWA_ALPHA);
        }
    }

    SIZE sz = MeasureContent();
    RECT rcTarget = ComputeTargetRect(sz.cx, sz.cy);
    if (!::EqualRect(&rcTarget, &m_lastRect))
    {
        m_lastRect = rcTarget;
        ::SetWindowPos(m_hWnd, nullptr,
            rcTarget.left, rcTarget.top,
            rcTarget.right - rcTarget.left, rcTarget.bottom - rcTarget.top,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
    }

    ::RedrawWindow(m_hWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
}

void CWin11TooltipWnd::Hide()
{
    m_pendingShow = false;
    m_visible = false;
    m_curAlpha = 0;

    if (m_hWnd && ::IsWindow(m_hWnd))
    {
        ::KillTimer(m_hWnd, TIMER_SHOW_DELAY);
        ::KillTimer(m_hWnd, TIMER_FADE);
        ::KillTimer(m_hWnd, TIMER_WATCHDOG);
        ::ShowWindow(m_hWnd, SW_HIDE);
    }
}

void CWin11TooltipWnd::Destroy()
{
    Hide();
    if (m_hWnd && ::IsWindow(m_hWnd))
    {
        ::DestroyWindow(m_hWnd);
    }
    m_hWnd = nullptr;
    if (m_hFont)
    {
        ::DeleteObject(m_hFont);
        m_hFont = nullptr;
    }
    m_fontDpi = 0;
    m_hAnchor = nullptr;
    m_hTaskbar = nullptr;
    m_text.clear();
    m_lines.clear();
    m_lastRect = RECT{};
}

void CWin11TooltipWnd::EnsureTopMost()
{
    if (m_hWnd && ::IsWindow(m_hWnd))
    {
        ::SetWindowPos(m_hWnd, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

bool CWin11TooltipWnd::EnsureWindowCreated()
{
    if (m_hWnd && ::IsWindow(m_hWnd))
        return true;

    HINSTANCE hInst = ::GetModuleHandleW(nullptr);
    static bool s_registered = false;
    if (!s_registered)
    {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &CWin11TooltipWnd::WndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = kTooltipClassName;
        wc.hbrBackground = nullptr;
        ATOM atom = ::RegisterClassExW(&wc);
        if (atom || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS)
            s_registered = true;
        else
            return false;
    }

    m_hWnd = ::CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED,
        kTooltipClassName,
        L"",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr,
        nullptr,
        hInst,
        this);

    return (m_hWnd && ::IsWindow(m_hWnd));
}

void CWin11TooltipWnd::EnsureFont(UINT dpi)
{
    UINT effDpi = (dpi > 0) ? dpi : 96;
    if (m_hFont && m_fontDpi == effDpi)
        return;

    if (m_hFont)
    {
        ::DeleteObject(m_hFont);
        m_hFont = nullptr;
    }

    LOGFONTW lf{};
    lf.lfHeight = -::MulDiv(9, static_cast<int>(effDpi), 72);
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy_s(lf.lfFaceName, L"Microsoft YaHei UI", _TRUNCATE);
    m_hFont = ::CreateFontIndirectW(&lf);
    m_fontDpi = effDpi;
}

void CWin11TooltipWnd::ApplyDwmAttributes()
{
    if (!m_hWnd || !::IsWindow(m_hWnd))
        return;

    PFN_DwmSetWindowAttribute fn = GetDwmSetWindowAttribute();
    if (!fn)
    {
        m_dwmRounded = false;
        return;
    }

    BOOL dark = m_lightTheme ? FALSE : TRUE;
    fn(m_hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE_VAL, &dark, sizeof(dark));

    DWORD pref = DWMWCP_ROUND_VAL;
    HRESULT hrCorner = fn(m_hWnd, DWMWA_WINDOW_CORNER_PREFERENCE_VAL, &pref, sizeof(pref));
    m_dwmRounded = SUCCEEDED(hrCorner);

    COLORREF borderColor = m_lightTheme ? RGB(214, 214, 214) : RGB(66, 66, 66);
    fn(m_hWnd, DWMWA_BORDER_COLOR_VAL, &borderColor, sizeof(borderColor));
}

void CWin11TooltipWnd::SplitLines()
{
    m_lines.clear();
    if (m_text.empty())
        return;

    size_t start = 0;
    const size_t len = m_text.size();
    while (start <= len)
    {
        size_t pos = m_text.find(L'\n', start);
        size_t end = (pos == std::wstring::npos) ? len : pos;
        size_t lineEnd = end;
        if (lineEnd > start && m_text[lineEnd - 1] == L'\r')
            --lineEnd;
        m_lines.push_back(m_text.substr(start, lineEnd - start));
        if (pos == std::wstring::npos)
            break;
        start = pos + 1;
    }

    while (!m_lines.empty() && m_lines.back().empty())
        m_lines.pop_back();
}

SIZE CWin11TooltipWnd::MeasureContent()
{
    EnsureFont(m_dpi);
    const int padX = ScaleDip(12, m_dpi);
    const int padY = ScaleDip(10, m_dpi);
    const int lineGap = ScaleDip(4, m_dpi);
    const int maxTextW = ScaleDip(400, m_dpi);

    HDC hdc = ::GetDC(m_hWnd);
    if (!hdc)
        return SIZE{ (std::max)(1, padX * 2), (std::max)(1, padY * 2) };

    HFONT oldFont = m_hFont ? static_cast<HFONT>(::SelectObject(hdc, m_hFont)) : nullptr;

    int maxW = 0;
    int totalH = 0;
    for (size_t i = 0; i < m_lines.size(); ++i)
    {
        const std::wstring& line = m_lines[i];
        int lineH = 0;
        if (line.empty())
        {
            TEXTMETRICW tm{};
            if (::GetTextMetricsW(hdc, &tm))
                lineH = tm.tmHeight;
        }
        else
        {
            RECT rcLine{ 0, 0, maxTextW, 0 };
            ::DrawTextW(hdc, line.c_str(), static_cast<int>(line.size()), &rcLine,
                DT_CALCRECT | DT_LEFT | DT_NOPREFIX | DT_WORDBREAK);
            if (rcLine.right > maxW)
                maxW = rcLine.right;
            lineH = rcLine.bottom;
        }
        totalH += lineH;
        if (i + 1 < m_lines.size())
            totalH += lineGap;
    }

    if (oldFont)
        ::SelectObject(hdc, oldFont);
    ::ReleaseDC(m_hWnd, hdc);

    int w = (std::min)(maxTextW, maxW) + padX * 2;
    int h = totalH + padY * 2;
    return SIZE{ (std::max)(1, w), (std::max)(1, h) };
}

RECT CWin11TooltipWnd::ComputeTargetRect(int tipW, int tipH) const
{
    RECT rcAnc{};
    RECT rcTb{};
    if (m_hAnchor && ::IsWindow(m_hAnchor))
        ::GetWindowRect(m_hAnchor, &rcAnc);
    if (m_hTaskbar && ::IsWindow(m_hTaskbar))
        ::GetWindowRect(m_hTaskbar, &rcTb);
    else
        rcTb = rcAnc;

    HMONITOR hMon = ::MonitorFromWindow((m_hTaskbar && ::IsWindow(m_hTaskbar)) ? m_hTaskbar : m_hAnchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(hMon, &mi))
    {
        mi.rcMonitor = RECT{ 0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN) };
    }
    const RECT& rcMon = mi.rcMonitor;

    const int gap = ScaleDip(8, m_dpi);
    const int edgeMargin = ScaleDip(8, m_dpi);
    const int monW = rcMon.right - rcMon.left;
    const int monH = rcMon.bottom - rcMon.top;
    const int tbW = rcTb.right - rcTb.left;
    const int tbH = rcTb.bottom - rcTb.top;

    auto clampInt = [](int v, int lo, int hi) -> int {
        if (hi < lo) return lo;
        return (std::max)(lo, (std::min)(v, hi));
    };

    int x = 0;
    int y = 0;
    if (tbW >= tbH)
    {
        // Horizontal taskbar (bottom or top)
        x = rcAnc.left + ((rcAnc.right - rcAnc.left) - tipW) / 2;
        x = clampInt(x, rcMon.left + edgeMargin, rcMon.right - edgeMargin - tipW);
        if (rcTb.top > rcMon.top + monH / 2)
        {
            // Bottom taskbar
            y = rcTb.top - gap - tipH;
            if (y < rcMon.top + edgeMargin)
                y = rcMon.top + edgeMargin;
        }
        else
        {
            // Top taskbar
            y = rcTb.bottom + gap;
            if (y > rcMon.bottom - edgeMargin - tipH)
                y = (std::max)(rcMon.top + edgeMargin, rcMon.bottom - edgeMargin - tipH);
        }
    }
    else
    {
        // Vertical taskbar (left or right)
        y = clampInt(rcAnc.top, rcMon.top + edgeMargin, rcMon.bottom - edgeMargin - tipH);
        if (rcTb.left < rcMon.left + monW / 2)
        {
            x = rcTb.right + gap;
            if (x > rcMon.right - edgeMargin - tipW)
                x = (std::max)(rcMon.left + edgeMargin, rcMon.right - edgeMargin - tipW);
        }
        else
        {
            x = rcTb.left - gap - tipW;
            if (x < rcMon.left + edgeMargin)
                x = rcMon.left + edgeMargin;
        }
    }

    return RECT{ x, y, x + tipW, y + tipH };
}

void CWin11TooltipWnd::ShowNow()
{
    m_pendingShow = false;
    if (!m_hWnd || !::IsWindow(m_hWnd))
        return;

    if (m_lines.empty() || !IsCursorOverAnchor(m_hAnchor))
    {
        Hide();
        return;
    }

    CWindowsSettingHelper::CheckWindows10LightTheme();
    m_lightTheme = CWindowsSettingHelper::IsWindows10LightTheme();
    m_targetAlpha = m_lightTheme ? 248 : 245;
    ApplyDwmAttributes();

    SIZE sz = MeasureContent();
    RECT rcTarget = ComputeTargetRect(sz.cx, sz.cy);
    m_lastRect = rcTarget;

    m_curAlpha = 0;
    ::SetLayeredWindowAttributes(m_hWnd, 0, 0, LWA_ALPHA);
    ::SetWindowPos(m_hWnd, HWND_TOPMOST,
        rcTarget.left, rcTarget.top,
        rcTarget.right - rcTarget.left, rcTarget.bottom - rcTarget.top,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_visible = true;
    ::RedrawWindow(m_hWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);

    m_fadeStartTick = ::GetTickCount64();
    ::SetTimer(m_hWnd, TIMER_FADE, kFadeStepMs, nullptr);
    ::SetTimer(m_hWnd, TIMER_WATCHDOG, kWatchdogMs, nullptr);
}

void CWin11TooltipWnd::OnTimer(UINT_PTR timerId)
{
    if (timerId == TIMER_SHOW_DELAY)
    {
        ::KillTimer(m_hWnd, TIMER_SHOW_DELAY);
        ShowNow();
        return;
    }

    if (timerId == TIMER_FADE)
    {
        if (!m_visible)
        {
            ::KillTimer(m_hWnd, TIMER_FADE);
            return;
        }
        double elapsed = static_cast<double>(::GetTickCount64() - m_fadeStartTick);
        double u = elapsed / kFadeDurationMs;
        if (u >= 1.0)
        {
            m_curAlpha = m_targetAlpha;
            ::SetLayeredWindowAttributes(m_hWnd, 0, m_curAlpha, LWA_ALPHA);
            ::KillTimer(m_hWnd, TIMER_FADE);
            return;
        }
        double inv = 1.0 - (std::max)(0.0, u);
        double eased = 1.0 - inv * inv * inv;
        m_curAlpha = static_cast<BYTE>(std::llround(static_cast<double>(m_targetAlpha) * eased));
        ::SetLayeredWindowAttributes(m_hWnd, 0, m_curAlpha, LWA_ALPHA);
        return;
    }

    if (timerId == TIMER_WATCHDOG)
    {
        if (!m_visible || !IsCursorOverAnchor(m_hAnchor))
        {
            Hide();
        }
        return;
    }
}

void CWin11TooltipWnd::Paint(HDC hdcPaint)
{
    RECT rcClient{};
    ::GetClientRect(m_hWnd, &rcClient);
    int w = rcClient.right - rcClient.left;
    int h = rcClient.bottom - rcClient.top;
    if (w <= 0 || h <= 0)
        return;

    EnsureFont(m_dpi);

    HDC hdcMem = ::CreateCompatibleDC(hdcPaint);
    HBITMAP hBmp = ::CreateCompatibleBitmap(hdcPaint, w, h);
    if (!hdcMem || !hBmp)
    {
        if (hBmp) ::DeleteObject(hBmp);
        if (hdcMem) ::DeleteDC(hdcMem);
        return;
    }

    HBITMAP oldBmp = static_cast<HBITMAP>(::SelectObject(hdcMem, hBmp));
    HFONT oldFont = m_hFont ? static_cast<HFONT>(::SelectObject(hdcMem, m_hFont)) : nullptr;

    COLORREF bgColor = m_lightTheme ? RGB(249, 249, 249) : RGB(44, 44, 44);
    COLORREF textColor = m_lightTheme ? RGB(26, 26, 26) : RGB(243, 243, 243);
    COLORREF borderColor = m_lightTheme ? RGB(214, 214, 214) : RGB(66, 66, 66);

    HBRUSH hBg = ::CreateSolidBrush(bgColor);
    ::FillRect(hdcMem, &rcClient, hBg);
    ::DeleteObject(hBg);

    if (!m_dwmRounded)
    {
        HBRUSH hBorder = ::CreateSolidBrush(borderColor);
        ::FrameRect(hdcMem, &rcClient, hBorder);
        ::DeleteObject(hBorder);
    }

    ::SetBkMode(hdcMem, TRANSPARENT);
    ::SetTextColor(hdcMem, textColor);

    const int padX = ScaleDip(12, m_dpi);
    const int padY = ScaleDip(10, m_dpi);
    const int lineGap = ScaleDip(4, m_dpi);
    const int availW = (std::max)(1, w - padX * 2);

    int curY = padY;
    for (size_t i = 0; i < m_lines.size(); ++i)
    {
        const std::wstring& line = m_lines[i];
        int lineH = 0;
        if (line.empty())
        {
            TEXTMETRICW tm{};
            if (::GetTextMetricsW(hdcMem, &tm))
                lineH = tm.tmHeight;
        }
        else
        {
            RECT rcCalc{ padX, curY, padX + availW, curY };
            ::DrawTextW(hdcMem, line.c_str(), static_cast<int>(line.size()), &rcCalc,
                DT_CALCRECT | DT_LEFT | DT_NOPREFIX | DT_WORDBREAK);
            RECT rcDraw{ padX, curY, padX + availW, rcCalc.bottom };
            ::DrawTextW(hdcMem, line.c_str(), static_cast<int>(line.size()), &rcDraw,
                DT_LEFT | DT_NOPREFIX | DT_WORDBREAK);
            lineH = rcCalc.bottom - curY;
        }
        curY += lineH + lineGap;
    }

    ::BitBlt(hdcPaint, 0, 0, w, h, hdcMem, 0, 0, SRCCOPY);

    if (oldFont) ::SelectObject(hdcMem, oldFont);
    ::SelectObject(hdcMem, oldBmp);
    ::DeleteObject(hBmp);
    ::DeleteDC(hdcMem);
}

LRESULT CALLBACK CWin11TooltipWnd::WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCCREATE)
    {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        auto* self = static_cast<CWin11TooltipWnd*>(cs ? cs->lpCreateParams : nullptr);
        ::SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return ::DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    auto* self = reinterpret_cast<CWin11TooltipWnd*>(::GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_TIMER:
        if (self)
        {
            self->OnTimer(static_cast<UINT_PTR>(wParam));
            return 0;
        }
        break;
    case WM_PAINT:
    {
        PAINTSTRUCT ps{};
        HDC hdc = ::BeginPaint(hWnd, &ps);
        if (self)
            self->Paint(hdc);
        ::EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_NCDESTROY:
        ::SetWindowLongPtrW(hWnd, GWLP_USERDATA, 0);
        if (self && self->m_hWnd == hWnd)
            self->m_hWnd = nullptr;
        break;
    default:
        break;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}
