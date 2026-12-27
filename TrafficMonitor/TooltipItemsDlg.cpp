// TooltipItemsDlg.cpp: 自定义托盘与任务栏悬停提示项目与顺序
//

#include "stdafx.h"
#include "TrafficMonitor.h"
#include "TooltipItemsDlg.h"
#include "afxdialogex.h"

IMPLEMENT_DYNAMIC(CTooltipItemsDlg, CBaseDialog)

CTooltipItemsDlg::CTooltipItemsDlg(unsigned int tooltip_items, const std::vector<int>& item_order, CWnd* pParent /*=nullptr*/)
    : CBaseDialog(IDD_TOOLTIP_ITEMS_DIALOG, pParent)
    , m_tooltip_items(tooltip_items)
    , m_item_order(NormalizeTooltipItemOrder(item_order))
{
}

CTooltipItemsDlg::~CTooltipItemsDlg()
{
}

CString CTooltipItemsDlg::GetTooltipItemDisplayName(int id)
{
    switch (id)
    {
    case TTI_TODAY_TRAFFIC:  return CCommon::LoadText(IDS_TRAFFIC_USED_TODAY);
    case TTI_UPLOAD_SPEED:   return CCommon::LoadText(IDS_UPLOAD);
    case TTI_DOWNLOAD_SPEED: return CCommon::LoadText(IDS_DOWNLOAD);
    case TTI_CPU_USAGE:      return CCommon::LoadText(IDS_CPU_USAGE);
    case TTI_MEMORY_USAGE:   return CCommon::LoadText(IDS_MEMORY_USAGE);
    case TTI_CPU_FREQ:       return CCommon::LoadText(IDS_CPU_FREQ);
    case TTI_GPU_USAGE:      return CCommon::LoadText(IDS_GPU_USAGE);
    case TTI_GPU_MEMORY:     return CCommon::LoadText(L"TXT_VRAM");
    case TTI_CPU_TEMP:       return CCommon::LoadText(IDS_CPU_TEMPERATURE);
    case TTI_GPU_TEMP:       return CCommon::LoadText(IDS_GPU_TEMPERATURE);
    case TTI_HDD_TEMP:       return CCommon::LoadText(IDS_HDD_TEMPERATURE);
    case TTI_MAINBOARD_TEMP: return CCommon::LoadText(IDS_MAINBOARD_TEMPERATURE);
    case TTI_HDD_USAGE:      return CCommon::LoadText(IDS_HDD_USAGE);
    case TTI_PLUGINS:        return CCommon::LoadText(L"TXT_TOOLTIP_ITEM_PLUGINS");
    default:                 return CString();
    }
}

void CTooltipItemsDlg::DoDataExchange(CDataExchange* pDX)
{
    CBaseDialog::DoDataExchange(pDX);
    DDX_Control(pDX, IDC_LIST1, m_list_ctrl);
}

CString CTooltipItemsDlg::GetDialogName() const
{
    return _T("TooltipItemsDlg");
}

BEGIN_MESSAGE_MAP(CTooltipItemsDlg, CBaseDialog)
    ON_BN_CLICKED(IDC_MOVE_UP_BUTTON, &CTooltipItemsDlg::OnBnClickedMoveUpButton)
    ON_BN_CLICKED(IDC_MOVE_DOWN_BUTTON, &CTooltipItemsDlg::OnBnClickedMoveDownButton)
    ON_BN_CLICKED(IDC_RESTORE_DEFAULT_BUTTON, &CTooltipItemsDlg::OnBnClickedRestoreDefaultButton)
    ON_LBN_SELCHANGE(IDC_LIST1, &CTooltipItemsDlg::OnLbnSelchangeList1)
    ON_CLBN_CHKCHANGE(IDC_LIST1, &CTooltipItemsDlg::OnCheckChanged)
END_MESSAGE_MAP()

BOOL CTooltipItemsDlg::OnInitDialog()
{
    CBaseDialog::OnInitDialog();

    SetIcon(theApp.GetMenuIcon(IDI_ITEM), FALSE);
    m_list_ctrl.SetItemHeight(0, DPI(20));
    ShowItems();
    EnableCtrl(-1);

    return TRUE;
}

void CTooltipItemsDlg::ShowItems()
{
    m_list_ctrl.ResetContent();
    for (int id : m_item_order)
    {
        const int idx = m_list_ctrl.AddString(GetTooltipItemDisplayName(id));
        m_list_ctrl.SetCheck(idx, (m_tooltip_items & TooltipItemBit(id)) != 0 ? TRUE : FALSE);
    }
}

void CTooltipItemsDlg::EnableCtrl(int list_selected)
{
    const int count = static_cast<int>(m_item_order.size());
    EnableDlgCtrl(IDC_MOVE_UP_BUTTON, list_selected > 0 && list_selected < count);
    EnableDlgCtrl(IDC_MOVE_DOWN_BUTTON, list_selected >= 0 && list_selected < count - 1);
}

void CTooltipItemsDlg::EnableDlgCtrl(UINT id, bool enable)
{
    CWnd* pCtrl = GetDlgItem(id);
    if (pCtrl != nullptr)
        pCtrl->EnableWindow(enable);
}

void CTooltipItemsDlg::OnBnClickedMoveUpButton()
{
    const int cur_index = m_list_ctrl.GetCurSel();
    if (cur_index > 0 && cur_index < static_cast<int>(m_item_order.size()))
    {
        std::swap(m_item_order[cur_index], m_item_order[cur_index - 1]);
        ShowItems();
        m_list_ctrl.SetCurSel(cur_index - 1);
        EnableCtrl(cur_index - 1);
    }
}

void CTooltipItemsDlg::OnBnClickedMoveDownButton()
{
    const int cur_index = m_list_ctrl.GetCurSel();
    if (cur_index >= 0 && cur_index < static_cast<int>(m_item_order.size()) - 1)
    {
        std::swap(m_item_order[cur_index], m_item_order[cur_index + 1]);
        ShowItems();
        m_list_ctrl.SetCurSel(cur_index + 1);
        EnableCtrl(cur_index + 1);
    }
}

void CTooltipItemsDlg::OnBnClickedRestoreDefaultButton()
{
    m_tooltip_items = TTI_DEFAULT_MASK;
    m_item_order = GetDefaultTooltipItemOrder();
    ShowItems();
    EnableCtrl(m_list_ctrl.GetCurSel());
}

void CTooltipItemsDlg::OnLbnSelchangeList1()
{
    EnableCtrl(m_list_ctrl.GetCurSel());
}

void CTooltipItemsDlg::OnCheckChanged()
{
    const int cur_index = m_list_ctrl.GetCurSel();
    if (cur_index >= 0 && cur_index < static_cast<int>(m_item_order.size()))
    {
        const unsigned int bit = TooltipItemBit(m_item_order[cur_index]);
        if (m_list_ctrl.GetCheck(cur_index) != 0)
            m_tooltip_items |= bit;
        else
            m_tooltip_items &= ~bit;
    }
}

void CTooltipItemsDlg::OnOK()
{
    bool any_checked = false;
    for (int id : m_item_order)
    {
        if ((m_tooltip_items & TooltipItemBit(id)) != 0)
        {
            any_checked = true;
            break;
        }
    }
    if (!any_checked)
    {
        MessageBox(CCommon::LoadText(IDS_SELECT_AT_LEASE_ONE_WARNING), NULL, MB_ICONWARNING | MB_OK);
        return;
    }
    CBaseDialog::OnOK();
}
