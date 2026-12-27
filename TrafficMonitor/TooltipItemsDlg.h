#pragma once
#include "BaseDialog.h"
#include "CommonData.h"
#include <vector>

// CTooltipItemsDlg 对话框：自定义托盘与任务栏悬停提示项目与顺序

class CTooltipItemsDlg : public CBaseDialog
{
    DECLARE_DYNAMIC(CTooltipItemsDlg)

public:
    CTooltipItemsDlg(unsigned int tooltip_items, const std::vector<int>& item_order, CWnd* pParent = nullptr);
    virtual ~CTooltipItemsDlg();

    unsigned int GetTooltipItems() const { return m_tooltip_items; }
    const std::vector<int>& GetItemOrder() const { return m_item_order; }

    static CString GetTooltipItemDisplayName(int id);

#ifdef AFX_DESIGN_TIME
    enum { IDD = IDD_TOOLTIP_ITEMS_DIALOG };
#endif

private:
    CCheckListBox m_list_ctrl;
    unsigned int m_tooltip_items{ TTI_DEFAULT_MASK };
    std::vector<int> m_item_order;

protected:
    virtual void DoDataExchange(CDataExchange* pDX);
    void ShowItems();
    void EnableCtrl(int list_selected);
    void EnableDlgCtrl(UINT id, bool enable);
    virtual CString GetDialogName() const override;

    DECLARE_MESSAGE_MAP()

public:
    virtual BOOL OnInitDialog();
    afx_msg void OnBnClickedMoveUpButton();
    afx_msg void OnBnClickedMoveDownButton();
    afx_msg void OnBnClickedRestoreDefaultButton();
    afx_msg void OnLbnSelchangeList1();
    afx_msg void OnCheckChanged();
    virtual void OnOK();
};
