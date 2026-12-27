#pragma once
#include "BaseDialog.h"

// CTaskbarTooltipItemsDlg 对话框

class CTaskbarTooltipItemsDlg : public CBaseDialog
{
    DECLARE_DYNAMIC(CTaskbarTooltipItemsDlg)

public:
    CTaskbarTooltipItemsDlg(CWnd* pParent = nullptr);
    virtual ~CTaskbarTooltipItemsDlg();

    void SetTooltipDisplayItem(const DisplayItemSet& display_item);
    DisplayItemSet GetTooltipDisplayItem() const;

    void SetTooltipPluginDisplayItem(const StringSet& plugin_item);
    const StringSet& GetTooltipPluginDisplayItem() const;

#ifdef AFX_DESIGN_TIME
    enum { IDD = IDD_TASKBAR_TOOLTIP_ITEMS_DIALOG };
#endif

private:
    CCheckListBox m_list_ctrl;
    DisplayItemSet m_tooltip_display_item;
    StringSet m_tooltip_plugin_item;
    std::vector<CommonDisplayItem> m_all_items;

protected:
    virtual void DoDataExchange(CDataExchange* pDX);
    void BuildItemList();
    void RefreshCheckStates();

    virtual CString GetDialogName() const override;

    DECLARE_MESSAGE_MAP()
public:
    virtual BOOL OnInitDialog();
    afx_msg void OnBnClickedRestoreDefaultButton();
    virtual void OnOK();
};
