#include "stdafx.h"
#include "Win11TooltipWnd.h"
#include "Win11SlotReserve.h"
#include "D2D1Support.h"
#include "WindowsSettingHelper.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
    const wchar_t kTooltipClassName[] = L"TMWin11TooltipWnd";

    constexpr UINT_PTR TIMER_SHOW_DELAY = 1;
    constexpr UINT_PTR TIMER_WATCHDOG = 3;

    constexpr UINT kShowDelayMs = 300;
    constexpr UINT kWatchdogMs = 120;

    constexpr float kPadXDip = 12.0f;
    constexpr float kPadYDip = 10.0f;
    constexpr float kLineGapDip = 3.5f;
    constexpr float kMaxTextWDip = 400.0f;

    constexpr DWORD DWMWA_USE_IMMERSIVE_DARK_MODE_VAL = 20;
    constexpr DWORD DWMWA_WINDOW_CORNER_PREFERENCE_VAL = 33;
    constexpr DWORD DWMWA_BORDER_COLOR_VAL = 34;
    constexpr DWORD DWMWCP_ROUND_VAL = 2;

    constexpr DWORD WCA_ACCENT_POLICY = 19;
    constexpr int ACCENT_ENABLE_ACRYLICBLURBEHIND = 4;

    struct DWM_MARGINS
    {
        int cxLeftWidth;
        int cxRightWidth;
        int cyTopHeight;
        int cyBottomHeight;
    };

    struct ACCENT_POLICY
    {
        int AccentState;
        int AccentFlags;
        DWORD GradientColor;
        int AnimationId;
    };

    struct WINDOWCOMPOSITIONATTRIBDATA
    {
        DWORD Attribute;
        PVOID Data;
        SIZE_T SizeOfData;
    };

    using PFN_DwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    using PFN_DwmExtendFrameIntoClientArea = HRESULT(WINAPI*)(HWND, const DWM_MARGINS*);
    using PFN_SetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, WINDOWCOMPOSITIONATTRIBDATA*);

    struct BackdropApis
    {
        PFN_DwmSetWindowAttribute setAttr{ nullptr };
        PFN_DwmExtendFrameIntoClientArea extendFrame{ nullptr };
        PFN_SetWindowCompositionAttribute setCompAttr{ nullptr };
    };

    const BackdropApis& GetBackdropApis()
    {
        static bool s_loaded = false;
        static BackdropApis s_apis{};
        if (!s_loaded)
        {
            s_loaded = true;
            if (HMODULE hDwm = ::LoadLibraryW(L"dwmapi.dll"))
            {
                s_apis.setAttr = reinterpret_cast<PFN_DwmSetWindowAttribute>(
                    ::GetProcAddress(hDwm, "DwmSetWindowAttribute"));
                s_apis.extendFrame = reinterpret_cast<PFN_DwmExtendFrameIntoClientArea>(
                    ::GetProcAddress(hDwm, "DwmExtendFrameIntoClientArea"));
            }
            if (HMODULE hUser = ::GetModuleHandleW(L"user32.dll"))
            {
                s_apis.setCompAttr = reinterpret_cast<PFN_SetWindowCompositionAttribute>(
                    ::GetProcAddress(hUser, "SetWindowCompositionAttribute"));
            }
        }
        return s_apis;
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

    if (m_usingNativeTooltip)
    {
        if (m_pSlotReserve && m_pSlotReserve->IsNativeTooltipReady())
        {
            RECT rcAnc{};
            if (m_hAnchor && ::IsWindow(m_hAnchor))
                ::GetWindowRect(m_hAnchor, &rcAnc);
            m_pSlotReserve->UpdateNativeTooltip(true, m_text, rcAnc);
            return;
        }
        m_usingNativeTooltip = false;
        ShowNow();
        return;
    }

    CWindowsSettingHelper::CheckWindows10LightTheme();
    bool newLight = CWindowsSettingHelper::IsWindows10LightTheme();
    if (newLight != m_lightTheme)
    {
        m_lightTheme = newLight;
        ApplyBackdropAndDwm();
        UpdateBrushes();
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

    if (m_usingNativeTooltip && m_pSlotReserve)
    {
        m_pSlotReserve->UpdateNativeTooltip(false, L"", RECT{});
    }
    m_usingNativeTooltip = false;

    if (m_hWnd && ::IsWindow(m_hWnd))
    {
        ::KillTimer(m_hWnd, TIMER_SHOW_DELAY);
        ::KillTimer(m_hWnd, TIMER_WATCHDOG);
        ::ShowWindow(m_hWnd, SW_HIDE);
    }
}

void CWin11TooltipWnd::Destroy()
{
    Hide();
    DiscardRenderTarget();
    m_pTextFormat.Reset();
    if (m_hWnd && ::IsWindow(m_hWnd))
    {
        ::DestroyWindow(m_hWnd);
    }
    m_hWnd = nullptr;
    m_hAnchor = nullptr;
    m_hTaskbar = nullptr;
    m_text.clear();
    m_lines.clear();
    m_lastRect = RECT{};
}

void CWin11TooltipWnd::EnsureTopMost()
{
    if (m_usingNativeTooltip)
        return;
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

    // No WS_EX_LAYERED: Win11 Acrylic backdrop works cleanly with D2D premultiplied alpha HwndRenderTarget.
    m_hWnd = ::CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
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

bool CWin11TooltipWnd::EnsureTextFormat()
{
    if (m_pTextFormat)
        return true;
    try
    {
        IDWriteFactory* pDWrite = CDWriteSupport::GetFactory();
        if (!pDWrite)
            return false;
        HRESULT hr = pDWrite->CreateTextFormat(
            L"Microsoft YaHei UI",
            nullptr,
            DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            12.0f, // 9pt in DIPs
            L"",
            m_pTextFormat.GetAddressOf());
        if (FAILED(hr) || !m_pTextFormat)
            return false;
        m_pTextFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        m_pTextFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        return true;
    }
    catch (...)
    {
        m_pTextFormat.Reset();
        return false;
    }
}

void CWin11TooltipWnd::DiscardRenderTarget()
{
    m_pBorderBrush.Reset();
    m_pTextBrush.Reset();
    m_pRenderTarget.Reset();
}

void CWin11TooltipWnd::UpdateBrushes()
{
    if (!m_pRenderTarget)
        return;

    D2D1_COLOR_F textColor = m_lightTheme
        ? D2D1::ColorF(0x1A1A1Au, 1.0f)
        : D2D1::ColorF(0xF3F3F3u, 1.0f);
    D2D1_COLOR_F borderColor = m_lightTheme
        ? D2D1::ColorF(0xD6D6D6u, 1.0f)
        : D2D1::ColorF(0x484848u, 1.0f);

    if (m_pTextBrush)
        m_pTextBrush->SetColor(textColor);
    else
        m_pRenderTarget->CreateSolidColorBrush(textColor, m_pTextBrush.GetAddressOf());

    if (m_pBorderBrush)
        m_pBorderBrush->SetColor(borderColor);
    else
        m_pRenderTarget->CreateSolidColorBrush(borderColor, m_pBorderBrush.GetAddressOf());
}

bool CWin11TooltipWnd::EnsureRenderTarget(int pixelW, int pixelH)
{
    if (!m_hWnd || !::IsWindow(m_hWnd) || pixelW <= 0 || pixelH <= 0)
        return false;

    D2D1_SIZE_U targetSize = D2D1::SizeU(static_cast<UINT32>(pixelW), static_cast<UINT32>(pixelH));
    if (m_pRenderTarget)
    {
        D2D1_SIZE_U cur = m_pRenderTarget->GetPixelSize();
        if (cur.width != targetSize.width || cur.height != targetSize.height)
            m_pRenderTarget->Resize(targetSize);
        m_pRenderTarget->SetDpi(static_cast<float>(m_dpi), static_cast<float>(m_dpi));
        return true;
    }

    try
    {
        ID2D1Factory* pFactory = CD2D1Support::GetFactory();
        if (!pFactory)
            return false;

        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(m_dpi),
            static_cast<float>(m_dpi));

        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
            m_hWnd,
            targetSize,
            D2D1_PRESENT_OPTIONS_NONE);

        HRESULT hr = pFactory->CreateHwndRenderTarget(
            rtProps,
            hwndProps,
            m_pRenderTarget.GetAddressOf());
        if (FAILED(hr) || !m_pRenderTarget)
            return false;

        m_pRenderTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        UpdateBrushes();
        return true;
    }
    catch (...)
    {
        DiscardRenderTarget();
        return false;
    }
}

void CWin11TooltipWnd::ApplyBackdropAndDwm()
{
    if (!m_hWnd || !::IsWindow(m_hWnd))
        return;

    const BackdropApis& apis = GetBackdropApis();
    if (apis.extendFrame)
    {
        const DWM_MARGINS margins{ -1, -1, -1, -1 };
        apis.extendFrame(m_hWnd, &margins);
    }

    m_dwmRounded = false;
    if (apis.setAttr)
    {
        BOOL dark = m_lightTheme ? FALSE : TRUE;
        apis.setAttr(m_hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE_VAL, &dark, sizeof(dark));

        DWORD pref = DWMWCP_ROUND_VAL;
        HRESULT hrCorner = apis.setAttr(m_hWnd, DWMWA_WINDOW_CORNER_PREFERENCE_VAL, &pref, sizeof(pref));
        m_dwmRounded = SUCCEEDED(hrCorner);

        COLORREF borderColor = m_lightTheme ? RGB(214, 214, 214) : RGB(72, 72, 72);
        apis.setAttr(m_hWnd, DWMWA_BORDER_COLOR_VAL, &borderColor, sizeof(borderColor));
    }

    m_acrylicEnabled = false;
    if (apis.setCompAttr)
    {
        ACCENT_POLICY accent{};
        accent.AccentState = ACCENT_ENABLE_ACRYLICBLURBEHIND;
        accent.AccentFlags = 2;
        // ABGR format: high-alpha dark charcoal (#262626 @ ~77%) or light (#F9F9F9 @ ~80%) matching Win11 native tray tooltip.
        accent.GradientColor = m_lightTheme ? 0xCCF9F9F9u : 0xC4262626u;
        accent.AnimationId = 0;

        WINDOWCOMPOSITIONATTRIBDATA data{};
        data.Attribute = WCA_ACCENT_POLICY;
        data.Data = &accent;
        data.SizeOfData = sizeof(accent);
        m_acrylicEnabled = (apis.setCompAttr(m_hWnd, &data) != FALSE);
    }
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
    const float scale = static_cast<float>(m_dpi > 0 ? m_dpi : 96) / 96.0f;
    if (!EnsureTextFormat())
    {
        return SIZE{
            (std::max)(1, static_cast<int>(std::ceil(kPadXDip * 2.0f * scale))),
            (std::max)(1, static_cast<int>(std::ceil(kPadYDip * 2.0f * scale)))
        };
    }

    IDWriteFactory* pDWrite = nullptr;
    try
    {
        pDWrite = CDWriteSupport::GetFactory();
    }
    catch (...)
    {
        pDWrite = nullptr;
    }
    if (!pDWrite)
    {
        return SIZE{
            (std::max)(1, static_cast<int>(std::ceil(kPadXDip * 2.0f * scale))),
            (std::max)(1, static_cast<int>(std::ceil(kPadYDip * 2.0f * scale)))
        };
    }

    float maxW = 0.0f;
    float totalH = 0.0f;
    for (size_t i = 0; i < m_lines.size(); ++i)
    {
        const std::wstring& line = m_lines[i];
        const wchar_t* textPtr = line.empty() ? L" " : line.c_str();
        UINT32 textLen = line.empty() ? 1u : static_cast<UINT32>(line.size());

        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(pDWrite->CreateTextLayout(
            textPtr, textLen, m_pTextFormat.Get(), kMaxTextWDip, 4096.0f, layout.GetAddressOf())) && layout)
        {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics)))
            {
                if (!line.empty() && metrics.widthIncludingTrailingWhitespace > maxW)
                    maxW = metrics.widthIncludingTrailingWhitespace;
                totalH += metrics.height;
            }
        }
        if (i + 1 < m_lines.size())
            totalH += kLineGapDip;
    }

    const float wDip = (std::min)(kMaxTextWDip, maxW) + kPadXDip * 2.0f;
    const float hDip = totalH + kPadYDip * 2.0f;
    return SIZE{
        (std::max)(1, static_cast<int>(std::ceil(wDip * scale))),
        (std::max)(1, static_cast<int>(std::ceil(hDip * scale)))
    };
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
        x = rcAnc.left + ((rcAnc.right - rcAnc.left) - tipW) / 2;
        x = clampInt(x, rcMon.left + edgeMargin, rcMon.right - edgeMargin - tipW);
        if (rcTb.top > rcMon.top + monH / 2)
        {
            y = rcTb.top - gap - tipH;
            if (y < rcMon.top + edgeMargin)
                y = rcMon.top + edgeMargin;
        }
        else
        {
            y = rcTb.bottom + gap;
            if (y > rcMon.bottom - edgeMargin - tipH)
                y = (std::max)(rcMon.top + edgeMargin, rcMon.bottom - edgeMargin - tipH);
        }
    }
    else
    {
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

    // 优先复用 explorer.exe 内的原生 XAML ToolTip，与 Win11 系统托盘提示 100% 同源
    if (m_pSlotReserve && m_pSlotReserve->IsNativeTooltipReady())
    {
        RECT rcAnc{};
        if (m_hAnchor && ::IsWindow(m_hAnchor))
            ::GetWindowRect(m_hAnchor, &rcAnc);
        m_pSlotReserve->UpdateNativeTooltip(true, m_text, rcAnc);
        if (::IsWindowVisible(m_hWnd))
            ::ShowWindow(m_hWnd, SW_HIDE);
        m_usingNativeTooltip = true;
        m_visible = true;
        ::SetTimer(m_hWnd, TIMER_WATCHDOG, kWatchdogMs, nullptr);
        return;
    }
    m_usingNativeTooltip = false;

    CWindowsSettingHelper::CheckWindows10LightTheme();
    m_lightTheme = CWindowsSettingHelper::IsWindows10LightTheme();
    ApplyBackdropAndDwm();

    SIZE sz = MeasureContent();
    RECT rcTarget = ComputeTargetRect(sz.cx, sz.cy);
    m_lastRect = rcTarget;

    ::SetWindowPos(m_hWnd, HWND_TOPMOST,
        rcTarget.left, rcTarget.top,
        rcTarget.right - rcTarget.left, rcTarget.bottom - rcTarget.top,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_visible = true;
    ::RedrawWindow(m_hWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);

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

    if (timerId == TIMER_WATCHDOG)
    {
        if (!m_visible || !IsCursorOverAnchor(m_hAnchor))
        {
            Hide();
        }
        return;
    }
}

void CWin11TooltipWnd::Paint()
{
    RECT rcClient{};
    ::GetClientRect(m_hWnd, &rcClient);
    int w = rcClient.right - rcClient.left;
    int h = rcClient.bottom - rcClient.top;
    if (w <= 0 || h <= 0)
        return;

    if (!EnsureTextFormat() || !EnsureRenderTarget(w, h))
        return;

    IDWriteFactory* pDWrite = nullptr;
    try
    {
        pDWrite = CDWriteSupport::GetFactory();
    }
    catch (...)
    {
        pDWrite = nullptr;
    }
    if (!pDWrite || !m_pTextBrush)
        return;

    m_pRenderTarget->BeginDraw();
    if (m_acrylicEnabled)
    {
        m_pRenderTarget->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    }
    else
    {
        m_pRenderTarget->Clear(m_lightTheme
            ? D2D1::ColorF(0xF9F9F9u, 1.0f)
            : D2D1::ColorF(0x2C2C2Cu, 1.0f));
    }

    float curYDip = kPadYDip;
    for (size_t i = 0; i < m_lines.size(); ++i)
    {
        const std::wstring& line = m_lines[i];
        const wchar_t* textPtr = line.empty() ? L" " : line.c_str();
        UINT32 textLen = line.empty() ? 1u : static_cast<UINT32>(line.size());

        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(pDWrite->CreateTextLayout(
            textPtr, textLen, m_pTextFormat.Get(), kMaxTextWDip, 4096.0f, layout.GetAddressOf())) && layout)
        {
            if (!line.empty())
            {
                m_pRenderTarget->DrawTextLayout(
                    D2D1::Point2F(kPadXDip, curYDip),
                    layout.Get(),
                    m_pTextBrush.Get());
            }
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics)))
                curYDip += metrics.height;
        }
        curYDip += kLineGapDip;
    }

    if (!m_dwmRounded && m_pBorderBrush)
    {
        D2D1_SIZE_F szDip = m_pRenderTarget->GetSize();
        m_pRenderTarget->DrawRectangle(
            D2D1::RectF(0.5f, 0.5f, szDip.width - 0.5f, szDip.height - 0.5f),
            m_pBorderBrush.Get(),
            1.0f);
    }

    HRESULT hr = m_pRenderTarget->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET)
    {
        DiscardRenderTarget();
        ::InvalidateRect(m_hWnd, nullptr, FALSE);
    }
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
        ::BeginPaint(hWnd, &ps);
        if (self)
            self->Paint();
        ::EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_NCDESTROY:
        ::SetWindowLongPtrW(hWnd, GWLP_USERDATA, 0);
        if (self && self->m_hWnd == hWnd)
        {
            self->DiscardRenderTarget();
            self->m_hWnd = nullptr;
        }
        break;
    default:
        break;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}
