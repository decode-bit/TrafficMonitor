#pragma once
#include <WinDef.h>
#include <vector>
#include <utility>
#include <memory>
#include <thread>

// Win11 任务栏窗口智能避让辅助类
// 原理：Windows 11 的任务栏按钮由 XAML/WinUI 直接绘制，普通窗口枚举无法获取其位置，
//       这里在独立后台 MTA 线程中通过 UI Automation（缓存批量读取）获取按钮真实屏幕边界，
//       并结合 Win32 窗口枚举收集第三方嵌入任务栏的窗口矩形。所有内部坐标均为屏幕绝对物理像素。
//       只负责回答“给定宽度是否存在无重叠落点”；找不到时返回 out_has_place=false，绝不退回原位重叠。
class CTaskbarAvoidHelper
{
public:
    CTaskbarAvoidHelper() = default;
    ~CTaskbarAvoidHelper();

    void Start(HWND h_taskbar, HWND h_self);
    void Stop();
    void ResetState();

    // 计算给定宽度下的无重叠位置（屏幕绝对物理像素 left）
    // origin_screen_left: 原版公式的首选原位（屏幕绝对 left）
    // cur_screen_left:    当前窗口实际的屏幕绝对 left（由 GetWindowRect 读取，不依赖成员变量推算）
    // out_has_place:      true=找到无重叠空位（或原位本身无重叠）；false=当前任务栏没有任何空位能完整放下 width
    int Compute(int origin_screen_left, int width, int bound_screen_left, int bound_screen_right,
        int scope, int pad_px, int cur_screen_left, bool& out_has_place);

    struct SharedContext;

private:
    std::shared_ptr<SharedContext> m_ctx;
    std::thread m_thread;

    // 以下成员仅在主线程访问
    int m_anchor_mode{ 0 };             // 0=在原位或未锚定；1=避让中且锚定左边缘；2=避让中且锚定右边缘
    int m_anchor_pos{ 0 };              // 锚点屏幕绝对 X 坐标
    ULONGLONG m_home_idle_since{ 0 };   // 原位持续满足回归条件的起始时间
};