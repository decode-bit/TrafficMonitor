#include "stdafx.h"
#include "TaskbarHelper.h"
#include <algorithm>

// 存储显示器信息
struct MonitorInfo
{
    HMONITOR hMonitor;
    CRect rect;
};

// 存储任务栏信息
struct TaskbarInfo
{
    HWND hwnd;
    CRect rect;
};

std::vector<MonitorInfo> monitors;
std::vector<TaskbarInfo> taskbars;

// 枚举显示器的回调函数
static BOOL CALLBACK MonitorEnumProc(HMONITOR hMonitor, HDC hdcMonitor, LPRECT lprcMonitor, LPARAM dwData)
{
    MonitorInfo info;
    info.hMonitor = hMonitor;
    info.rect = *lprcMonitor;
    if (!info.rect.IsRectEmpty())
        monitors.push_back(info);
    else
        ASSERT(FALSE);
    return TRUE;
}

// 通过 FindWindowExW 跨 Z 序 band 遍历副屏任务栏，避免 Win11 打开副屏开始菜单时 EnumWindows 暂时漏掉被提层窗口
static void CollectSecondaryTaskbars(std::vector<TaskbarInfo>& out)
{
    out.clear();
    HWND hCur = nullptr;
    for (int i = 0; i < 32; ++i)
    {
        hCur = ::FindWindowExW(nullptr, hCur, L"Shell_SecondaryTrayWnd", nullptr);
        if (!hCur)
            break;
        bool dup = false;
        for (const auto& existing : out)
        {
            if (existing.hwnd == hCur)
            {
                dup = true;
                break;
            }
        }
        if (dup)
            break;
        TaskbarInfo info;
        info.hwnd = hCur;
        ::GetWindowRect(hCur, &info.rect);
        out.push_back(info);
    }
}

// 比较函数：按显示器的左上角坐标排序
static bool CompareTaskbarByMonitorOrder(const TaskbarInfo& a, const TaskbarInfo& b)
{
    // 遍历所有显示器
    for (const auto& monitor : monitors)
    {
        // 检查任务栏 a 是否在当前显示器内
        bool aInMonitor = (a.rect.left >= monitor.rect.left && a.rect.top >= monitor.rect.top);
        // 检查任务栏 b 是否在当前显示器内
        bool bInMonitor = (b.rect.left >= monitor.rect.left && b.rect.top >= monitor.rect.top);

        // 如果 a 在当前显示器内而 b 不在，则 a 应该在 b 前面
        if (aInMonitor && !bInMonitor)
            return true;
        // 如果 b 在当前显示器内而 a 不在，则 b 应该在 a 前面
        if (bInMonitor && !aInMonitor)
            return false;
        // 如果 a 和 b 都在当前显示器内，则按任务栏的位置排序
        if (aInMonitor && bInMonitor)
        {
            if (a.rect.left != b.rect.left)
                return a.rect.left < b.rect.left;
            return a.rect.top < b.rect.top;
        }
    }
    // 默认情况下，a 和 b 相等
    return false;
}

void CTaskbarHelper::GetAllSecondaryDisplayTaskbar(std::vector<HWND>& secondary_taskbars)
{
    monitors.clear();
    taskbars.clear();
    secondary_taskbars.clear();

    // 获取所有显示器信息
    EnumDisplayMonitors(NULL, NULL, MonitorEnumProc, 0);

    // 获取所有任务栏句柄（跨 Z 序 band）
    CollectSecondaryTaskbars(taskbars);

    // 按显示器顺序对任务栏排序
    std::sort(taskbars.begin(), taskbars.end(), CompareTaskbarByMonitorOrder);

    //保存任务栏句柄
    for (const auto& taskbar : taskbars)
    {
        secondary_taskbars.push_back(taskbar.hwnd);
    }
}

int CTaskbarHelper::GetDisplayNum()
{
    monitors.clear();
    EnumDisplayMonitors(NULL, NULL, MonitorEnumProc, 0);
    return static_cast<int>(monitors.size());
}

int CTaskbarHelper::GetSecondaryTaskbarNum()
{
    taskbars.clear();
    CollectSecondaryTaskbars(taskbars);
    return static_cast<int>(taskbars.size());
}
