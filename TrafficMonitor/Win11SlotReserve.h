#pragma once
#include <Windows.h>
#include <string>

// 与 TMTaskbarReserve.dll（放在 TrafficMonitor.exe 同目录）配套的共享内存通信与自动注入封装。
// 设计原则：
//  1. UI 线程绝不执行注入等待，所有 LoadLibrary 远程注入都在独立后台线程完成；
//  2. 开启时通知 explorer 内的模块预留独立槽位，预留生效后返回槽位屏幕左坐标供窗口固定摆放；
//  3. 关闭开关、窗口销毁或主程序退出时主动通知还原，explorer 内模块另带进程存活与心跳超时双保险。
class CWin11SlotReserve
{
public:
    CWin11SlotReserve() = default;
    ~CWin11SlotReserve();

    // 每次位置调整周期（100ms）调用。
    // enable 为 true 且预留已生效时返回 true，并通过 outSlotLeftScreen 给出窗口应放置的屏幕绝对左 X 坐标；
    // 其他情况返回 false（调用方使用原版原位摆放）。
    bool Sync(bool enable, int windowWidthPx, HWND hTaskbar, int& outSlotLeftScreen);

    // 主动关闭预留并等待模块还原（幂等，可多次调用）
    void Release();

private:
    bool EnsureSharedMem();
    bool CheckDllAliveAndMaybeInject(DWORD trayPid);

    void* m_pView{ nullptr };          // TMReserveShared*（避免在头文件暴露结构体）
    HANDLE m_hMap{ nullptr };
    bool m_wasEnabled{ false };
    LONG m_lastDllHb{ -1 };
    ULONGLONG m_lastDllHbTick{ 0 };
    ULONGLONG m_lastHbWriteTick{ 0 };
    ULONGLONG m_lastInjectTick{ 0 };
};
