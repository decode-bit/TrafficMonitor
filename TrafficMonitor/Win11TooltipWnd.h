#pragma once
#include <Windows.h>
#include <string>
#include <vector>

class CWin11TooltipWnd
{
public:
    CWin11TooltipWnd() = default;
    ~CWin11TooltipWnd();

    CWin11TooltipWnd(const CWin11TooltipWnd&) = delete;
    CWin11TooltipWnd& operator=(const CWin11TooltipWnd&) = delete;

    void OnAnchorMouseMove(HWND hAnchor, HWND hTaskbar, UINT dpi, const std::wstring& text);
    void UpdateText(const std::wstring& text, HWND hAnchor, HWND hTaskbar, UINT dpi);
    void Hide();
    void Destroy();
    void EnsureTopMost();

    bool IsVisible() const { return m_visible; }
    bool IsPending() const { return m_pendingShow; }

private:
    static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    bool EnsureWindowCreated();
    void EnsureFont(UINT dpi);
    void ApplyDwmAttributes();
    void SplitLines();
    SIZE MeasureContent();
    RECT ComputeTargetRect(int tipW, int tipH) const;
    void ShowNow();
    void OnTimer(UINT_PTR timerId);
    void Paint(HDC hdcPaint);

private:
    HWND m_hWnd{ nullptr };
    HWND m_hAnchor{ nullptr };
    HWND m_hTaskbar{ nullptr };
    UINT m_dpi{ 96 };
    std::wstring m_text;
    std::vector<std::wstring> m_lines;
    HFONT m_hFont{ nullptr };
    UINT m_fontDpi{ 0 };
    bool m_visible{ false };
    bool m_pendingShow{ false };
    bool m_lightTheme{ false };
    bool m_dwmRounded{ false };
    BYTE m_curAlpha{ 0 };
    BYTE m_targetAlpha{ 245 };
    ULONGLONG m_fadeStartTick{ 0 };
    RECT m_lastRect{};
};
