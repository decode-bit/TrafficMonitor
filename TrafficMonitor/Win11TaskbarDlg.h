#pragma once
#include "TaskBarDlg.h"
#include "TaskbarAvoidHelper.h"
#include "Win11SlotReserve.h"

class CWin11TaskbarDlg :
    public CTaskBarDlg
{
public:
    ~CWin11TaskbarDlg();

private:
    // 通过 CTaskBarDlg 继承
    void InitTaskbarWnd() override;
    virtual void AdjustTaskbarWndPos(bool force_adjust) override;
    void ResetTaskbarPos() override;
    virtual HWND GetParentHwnd() override;

    afx_msg void OnDestroy();
    DECLARE_MESSAGE_MAP()

    HWND m_hNotify;     //任务栏通知区域的句柄
    HWND m_hStart;      //开始按钮的句柄
    CRect m_rcNotify;   //任务栏通知区域的矩形区域
    CRect m_rcStart;    //开始按钮的矩形区域
    int m_last_notify_width{};
    int m_last_start_pos{};

    CTaskbarAvoidHelper m_avoid_helper;
    CWin11SlotReserve m_slot_reserve;
    CRect m_last_moved_rect;
    bool m_has_last_moved_rect{ false };
    bool m_auto_hidden_by_crowd{ false };

    int CalcOriginClientLeft(int width, const CRect& rcNotifyScr) const;

    // 通过 CTaskBarDlg 继承
    void CheckTaskbarOnTopOrBottom() override;

};
