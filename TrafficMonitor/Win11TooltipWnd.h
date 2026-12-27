#pragma once
#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>

class CWin11SlotReserve;

class CWin11TooltipWnd
{
public:
    CWin11TooltipWnd() = default;
    ~CWin11TooltipWnd();

    CWin11TooltipWnd(const CWin11TooltipWnd&) = delete;
    CWin11TooltipWnd& operator=(const CWin11TooltipWnd&) = delete;

    void SetSlotReserve(CWin11SlotReserve* p) { m_pSlotReserve = p; }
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
    bool EnsureTextFormat();
    bool EnsureRenderTarget(int pixelW, int pixelH);
    void DiscardRenderTarget();
    void UpdateBrushes();
    void ApplyBackdropAndDwm();
    void SplitLines();
    SIZE MeasureContent();
    RECT ComputeTargetRect(int tipW, int tipH) const;
    void ShowNow();
    void OnTimer(UINT_PTR timerId);
    void Paint();

private:
    HWND m_hWnd{ nullptr };
    HWND m_hAnchor{ nullptr };
    HWND m_hTaskbar{ nullptr };
    UINT m_dpi{ 96 };
    std::wstring m_text;
    std::vector<std::wstring> m_lines;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> m_pRenderTarget;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_pTextBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_pBorderBrush;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_pTextFormat;
    bool m_visible{ false };
    bool m_pendingShow{ false };
    bool m_lightTheme{ false };
    bool m_dwmRounded{ false };
    bool m_acrylicEnabled{ false };
    CWin11SlotReserve* m_pSlotReserve{ nullptr };
    bool m_usingNativeTooltip{ false };
    RECT m_lastRect{};
};
