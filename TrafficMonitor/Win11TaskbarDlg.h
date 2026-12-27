#pragma once
#include "TaskBarDlg.h"
#include "Win11SlotReserve.h"
class CWin11TaskbarDlg :
    public CTaskBarDlg
{
public:
    ~CWin11TaskbarDlg() override;

private:
    // 通过 CTaskBarDlg 继承
    void InitTaskbarWnd() override;
    virtual void AdjustTaskbarWndPos(bool force_adjust) override;
    void ResetTaskbarPos() override;
    virtual HWND GetParentHwnd() override;
    bool SelfManagedScreenPos() const override { return true; }
    CWin11SlotReserve* GetSlotReserve() override { return &m_slotReserve; }

    HWND m_hNotify;     //任务栏通知区域的句柄
    HWND m_hStart;      //开始按钮的句柄
    CRect m_rcNotify;   //任务栏通知区域的矩形区域
    CRect m_rcStart;     //开始按钮的矩形区域
    int m_last_notify_width{};
    int m_last_start_pos{};
    CWin11SlotReserve m_slotReserve;  // Win11 原生槽位预留协调器（不精简、不隐藏、不改原版定位）

    // 通过 CTaskBarDlg 继承
    void CheckTaskbarOnTopOrBottom() override;

};

