#pragma once
#include <WinDef.h>
#include <vector>
#include <utility>
#include <memory>
#include <thread>

// Win11 任务栏窗口智能避让辅助类
// 原理：Windows 11 的任务栏按钮由 XAML 直接绘制，普通窗口枚举无法获取其位置，
//       这里在独立后台线程中通过 UI Automation 读取任务栏各按钮的真实屏幕边界，
//       并结合 Win32 窗口枚举收集其他程序嵌入任务栏的窗口矩形，计算所有“空闲段”，
//       在主线程中仅读取缓存快照做轻量位置决策，避免阻塞界面刷新。
class CTaskbarAvoidHelper
{
public:
    CTaskbarAvoidHelper() = default;
    ~CTaskbarAvoidHelper();

    // 启动后台探测线程（重复调用安全）。句柄按值保存在共享上下文中，后台线程不访问本对象指针。
    void Start(HWND h_taskbar, HWND h_self);
    // 停止后台线程；若 UIA 调用极端卡顿导致超时，则安全分离线程，共享上下文由 shared_ptr 保活。
    void Stop();
    // 重置避让状态（例如用户修改设置后需要立即重新评估原位）
    void ResetState();

    // 计算避让后的窗口左边缘（相对任务栏左边缘的物理像素坐标）
    // origin_left:   原版逻辑计算出的首选原位左边缘
    // width:         当前窗口宽度
    // bound_left:    允许摆放区域的左边界（相对任务栏左边缘）
    // bound_right:   允许摆放区域的右边界（相对任务栏左边缘，一般取通知区左边缘附近）
    // scope:         避让偏好：0=原位优先，就近找空位；1=优先左侧空位；2=优先右侧空位
    // pad:           基础安全间距（像素）
    int Compute(int origin_left, int width, int bound_left, int bound_right, int scope, int pad);

    struct SharedContext;

private:
    std::shared_ptr<SharedContext> m_ctx;
    std::thread m_thread;

    // 以下成员仅在主线程访问，无需加锁
    int m_anchor_mode{ 0 };            // 0=跟随原位；1=避让中且锚定左边缘；2=避让中且锚定右边缘
    int m_anchor_pos{ 0 };             // 模式1为左边缘坐标，模式2为右边缘坐标（相对任务栏左边缘）
    ULONGLONG m_home_idle_since{ 0 };  // 原位持续满足宽敞回归条件的起始时间
    ULONGLONG m_last_fallback_time{ 0 };// 上一次极端拥挤兜底重排的时间，防止频繁抖动
};
