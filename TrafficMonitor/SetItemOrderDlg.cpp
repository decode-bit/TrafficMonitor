// SetItemOrderDlg.cpp: 实现文件
//

#include "stdafx.h"
#include "TrafficMonitor.h"
#include "SetItemOrderDlg.h"
#include "afxdialogex.h"
#include <uxtheme.h>
#include <vsstyle.h>

#pragma comment(lib, "uxtheme.lib")

// CSetItemOrderDlg 对话框

IMPLEMENT_DYNAMIC(CSetItemOrderDlg, CBaseDialog)

CSetItemOrderDlg::CSetItemOrderDlg(CWnd* pParent /*=nullptr*/)
    : CBaseDialog(IDD_SELECT_ORDER_DIALOG, pParent), m_item_order(true)
{
    m_item_order.Init();
    m_tooltip_display_item = GetDefaultTooltipDisplayItems();
}

CSetItemOrderDlg::~CSetItemOrderDlg()
{
}

void CSetItemOrderDlg::SetItemOrder(const std::vector<int>& item_order)
{
    m_item_order.SetOrder(item_order);
}

const std::vector<int>& CSetItemOrderDlg::GetItemOrder() const
{
    return m_item_order.GetItemOrderConst();
}

void CSetItemOrderDlg::SetDisplayItem(const DisplayItemSet& display_item)
{
    m_display_item = display_item;
}

DisplayItemSet CSetItemOrderDlg::GetDisplayItem() const
{
    return m_display_item;
}

void CSetItemOrderDlg::SetPluginDisplayItem(const StringSet& plugin_item)
{
    m_plugin_item = plugin_item;
}

const StringSet& CSetItemOrderDlg::GetPluginDisplayItem() const
{
    return m_plugin_item;
}

void CSetItemOrderDlg::SetTooltipDisplayItem(const DisplayItemSet& display_item)
{
    m_tooltip_display_item = display_item;
}

DisplayItemSet CSetItemOrderDlg::GetTooltipDisplayItem() const
{
    return m_tooltip_display_item;
}

void CSetItemOrderDlg::SetTooltipPluginDisplayItem(const StringSet& plugin_item)
{
    m_tooltip_plugin_item = plugin_item;
}

const StringSet& CSetItemOrderDlg::GetTooltipPluginDisplayItem() const
{
    return m_tooltip_plugin_item;
}

void CSetItemOrderDlg::DoDataExchange(CDataExchange* pDX)
{
    CBaseDialog::DoDataExchange(pDX);
    DDX_Control(pDX, IDC_LIST1, m_list_ctrl);
}


BEGIN_MESSAGE_MAP(CSetItemOrderDlg, CBaseDialog)
    ON_BN_CLICKED(IDC_MOVE_UP_BUTTON, &CSetItemOrderDlg::OnBnClickedMoveUpButton)
    ON_BN_CLICKED(IDC_MOVE_DOWN_BUTTON, &CSetItemOrderDlg::OnBnClickedMoveDownButton)
    ON_BN_CLICKED(IDC_RESTORE_DEFAULT_BUTTON, &CSetItemOrderDlg::OnBnClickedRestoreDefaultButton)
    ON_NOTIFY(NM_CUSTOMDRAW, IDC_LIST1, &CSetItemOrderDlg::OnNMCustomdrawList1)
    ON_NOTIFY(NM_CLICK, IDC_LIST1, &CSetItemOrderDlg::OnNMClickList1)
    ON_NOTIFY(NM_DBLCLK, IDC_LIST1, &CSetItemOrderDlg::OnNMClickList1)
    ON_NOTIFY(LVN_ITEMCHANGED, IDC_LIST1, &CSetItemOrderDlg::OnLvnItemchangedList1)
END_MESSAGE_MAP()


// CSetItemOrderDlg 消息处理程序

static int FindOrderSlot(const std::vector<int>& order, const std::vector<CommonDisplayItem>& base_items, CommonDisplayItem target)
{
    for (size_t pos = 0; pos < order.size(); ++pos)
    {
        const int idx = order[pos];
        if (idx >= 0 && idx < static_cast<int>(base_items.size()) && base_items[idx] == target)
            return static_cast<int>(pos);
    }
    return -1;
}

BOOL CSetItemOrderDlg::OnInitDialog()
{
    CBaseDialog::OnInitDialog();

    SetIcon(theApp.GetMenuIcon(IDI_ITEM), FALSE);

    m_list_ctrl.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
    if (m_row_height_img.Create(1, DPI(22), ILC_COLOR32, 1, 1))
        m_list_ctrl.SetImageList(&m_row_height_img, LVSIL_SMALL);

    CRect rc;
    m_list_ctrl.GetClientRect(rc);
    const int col1_w = DPI(54);
    const int col2_w = DPI(64);
    const int scroll_w = ::GetSystemMetrics(SM_CXVSCROLL);
    const int col0_w = (std::max)(DPI(90), rc.Width() - col1_w - col2_w - scroll_w - 4);

    m_list_ctrl.InsertColumn(0, CCommon::LoadText(IDS_ITEM), LVCFMT_LEFT, col0_w);
    m_list_ctrl.InsertColumn(1, CCommon::LoadText(L"TXT_COL_TASKBAR"), LVCFMT_CENTER, col1_w);
    m_list_ctrl.InsertColumn(2, CCommon::LoadText(L"TXT_COL_TOOLTIP"), LVCFMT_CENTER, col2_w);

    EnableCtrl(-1);
    ShowItem();

    return TRUE;
}

void CSetItemOrderDlg::ShowItem()
{
    m_list_ctrl.SetRedraw(FALSE);
    m_list_ctrl.DeleteAllItems();
    m_all_displayed_item = m_item_order.GetAllDisplayItemsWithOrder();
    for (int i = 0; i < static_cast<int>(m_all_displayed_item.size()); ++i)
    {
        m_list_ctrl.InsertItem(i, CTaskbarItemOrderHelper::GetItemDisplayName(m_all_displayed_item[i]));
        m_list_ctrl.SetItemText(i, 1, _T(""));
        m_list_ctrl.SetItemText(i, 2, _T(""));
    }
    m_list_ctrl.SetRedraw(TRUE);
    m_list_ctrl.Invalidate();
}

int CSetItemOrderDlg::GetSelectedRow() const
{
    return m_list_ctrl.GetNextItem(-1, LVNI_SELECTED);
}

void CSetItemOrderDlg::SelectRow(int row)
{
    if (row >= 0 && row < m_list_ctrl.GetItemCount())
    {
        m_list_ctrl.SetItemState(row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        m_list_ctrl.EnsureVisible(row, FALSE);
    }
}

void CSetItemOrderDlg::EnableCtrl(int list_selected)
{
    const int count = static_cast<int>(m_all_displayed_item.size());
    EnableDlgCtrl(IDC_MOVE_UP_BUTTON, list_selected > 0 && list_selected < count);
    EnableDlgCtrl(IDC_MOVE_DOWN_BUTTON, list_selected >= 0 && list_selected < count - 1);
}

void CSetItemOrderDlg::EnableDlgCtrl(UINT id, bool enable)
{
    CWnd* pCtrl = GetDlgItem(id);
    if (pCtrl != nullptr)
        pCtrl->EnableWindow(enable);
}

bool CSetItemOrderDlg::GetItemChecked(CommonDisplayItem item) const
{
    if (item.IsPlugin())
    {
        if (item.PluginItem() != nullptr)
            return m_plugin_item.Contains(item.PluginItem()->GetItemId());
        return false;
    }
    return m_display_item.Contains(item.ItemType());
}

void CSetItemOrderDlg::SaveItemChecked(CommonDisplayItem item, bool checked)
{
    if (item.IsPlugin())
    {
        if (item.PluginItem() != nullptr)
            m_plugin_item.SetStrContained(item.PluginItem()->GetItemId(), checked);
    }
    else
    {
        if (checked)
            m_display_item.Add(item.ItemType());
        else
            m_display_item.Remove(item.ItemType());
    }
}

bool CSetItemOrderDlg::GetTooltipItemChecked(CommonDisplayItem item) const
{
    if (item.IsPlugin())
    {
        if (item.PluginItem() != nullptr)
            return m_tooltip_plugin_item.Contains(item.PluginItem()->GetItemId());
        return false;
    }
    return m_tooltip_display_item.Contains(item.ItemType());
}

void CSetItemOrderDlg::SaveTooltipItemChecked(CommonDisplayItem item, bool checked)
{
    if (item.IsPlugin())
    {
        if (item.PluginItem() != nullptr)
            m_tooltip_plugin_item.SetStrContained(item.PluginItem()->GetItemId(), checked);
    }
    else
    {
        if (checked)
            m_tooltip_display_item.Add(item.ItemType());
        else
            m_tooltip_display_item.Remove(item.ItemType());
    }
}

void CSetItemOrderDlg::OnNMCustomdrawList1(NMHDR* pNMHDR, LRESULT* pResult)
{
    NMLVCUSTOMDRAW* pLVCD = reinterpret_cast<NMLVCUSTOMDRAW*>(pNMHDR);
    *pResult = CDRF_DODEFAULT;

    if (pLVCD->nmcd.dwDrawStage == CDDS_PREPAINT)
    {
        *pResult = CDRF_NOTIFYITEMDRAW;
        return;
    }
    if (pLVCD->nmcd.dwDrawStage == CDDS_ITEMPREPAINT)
    {
        *pResult = CDRF_NOTIFYSUBITEMDRAW;
        return;
    }
    if (pLVCD->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM) &&
        (pLVCD->iSubItem == 1 || pLVCD->iSubItem == 2))
    {
        const int row = static_cast<int>(pLVCD->nmcd.dwItemSpec);
        if (row < 0 || row >= static_cast<int>(m_all_displayed_item.size()))
            return;

        HDC hdc = pLVCD->nmcd.hdc;
        CRect rc;
        m_list_ctrl.GetSubItemRect(row, pLVCD->iSubItem, LVIR_BOUNDS, rc);

        const bool selected = (m_list_ctrl.GetItemState(row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        ::FillRect(hdc, &rc, ::GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));

        const CommonDisplayItem& item = m_all_displayed_item[row];
        const bool checked = (pLVCD->iSubItem == 1) ? GetItemChecked(item) : GetTooltipItemChecked(item);

        const int box_size = DPI(14);
        CRect rc_box;
        rc_box.left = rc.left + (rc.Width() - box_size) / 2;
        rc_box.top = rc.top + (rc.Height() - box_size) / 2;
        rc_box.right = rc_box.left + box_size;
        rc_box.bottom = rc_box.top + box_size;

        HTHEME hTheme = ::OpenThemeData(m_list_ctrl.m_hWnd, L"BUTTON");
        if (hTheme != nullptr)
        {
            ::DrawThemeBackground(hTheme, hdc, BP_CHECKBOX, checked ? CBS_CHECKEDNORMAL : CBS_UNCHECKEDNORMAL, &rc_box, nullptr);
            ::CloseThemeData(hTheme);
        }
        else
        {
            ::DrawFrameControl(hdc, &rc_box, DFC_BUTTON, DFCS_BUTTONCHECK | (checked ? DFCS_CHECKED : 0));
        }

        *pResult = CDRF_SKIPDEFAULT;
    }
}

void CSetItemOrderDlg::OnNMClickList1(NMHDR* pNMHDR, LRESULT* pResult)
{
    LPNMITEMACTIVATE pInfo = reinterpret_cast<LPNMITEMACTIVATE>(pNMHDR);
    LVHITTESTINFO hti{};
    hti.pt = pInfo->ptAction;
    m_list_ctrl.SubItemHitTest(&hti);

    if (hti.iItem >= 0 && hti.iItem < static_cast<int>(m_all_displayed_item.size()))
    {
        CommonDisplayItem item = m_all_displayed_item[hti.iItem];
        if (hti.iSubItem == 1)
        {
            SaveItemChecked(item, !GetItemChecked(item));
            m_list_ctrl.RedrawItems(hti.iItem, hti.iItem);
            m_list_ctrl.UpdateWindow();
        }
        else if (hti.iSubItem == 2)
        {
            SaveTooltipItemChecked(item, !GetTooltipItemChecked(item));
            m_list_ctrl.RedrawItems(hti.iItem, hti.iItem);
            m_list_ctrl.UpdateWindow();
        }
    }
    *pResult = 0;
}

void CSetItemOrderDlg::OnLvnItemchangedList1(NMHDR* pNMHDR, LRESULT* pResult)
{
    UNREFERENCED_PARAMETER(pNMHDR);
    EnableCtrl(GetSelectedRow());
    *pResult = 0;
}

void CSetItemOrderDlg::OnBnClickedMoveUpButton()
{
    const int cur = GetSelectedRow();
    if (cur <= 0 || cur >= static_cast<int>(m_all_displayed_item.size()))
        return;

    auto& item_list = m_item_order.GetItemOrder();
    const auto& all_set = theApp.m_plugins.AllDisplayItemsWithPlugins();
    std::vector<CommonDisplayItem> base_items(all_set.begin(), all_set.end());
    const int slot_a = FindOrderSlot(item_list, base_items, m_all_displayed_item[cur]);
    const int slot_b = FindOrderSlot(item_list, base_items, m_all_displayed_item[cur - 1]);
    if (slot_a >= 0 && slot_b >= 0)
    {
        std::swap(item_list[slot_a], item_list[slot_b]);
        ShowItem();
        SelectRow(cur - 1);
        EnableCtrl(cur - 1);
    }
}

void CSetItemOrderDlg::OnBnClickedMoveDownButton()
{
    const int cur = GetSelectedRow();
    if (cur < 0 || cur >= static_cast<int>(m_all_displayed_item.size()) - 1)
        return;

    auto& item_list = m_item_order.GetItemOrder();
    const auto& all_set = theApp.m_plugins.AllDisplayItemsWithPlugins();
    std::vector<CommonDisplayItem> base_items(all_set.begin(), all_set.end());
    const int slot_a = FindOrderSlot(item_list, base_items, m_all_displayed_item[cur]);
    const int slot_b = FindOrderSlot(item_list, base_items, m_all_displayed_item[cur + 1]);
    if (slot_a >= 0 && slot_b >= 0)
    {
        std::swap(item_list[slot_a], item_list[slot_b]);
        ShowItem();
        SelectRow(cur + 1);
        EnableCtrl(cur + 1);
    }
}

void CSetItemOrderDlg::OnBnClickedRestoreDefaultButton()
{
    auto item_list = m_item_order.GetItemOrder();
    std::sort(item_list.begin(), item_list.end());
    m_item_order.SetOrder(item_list);
    m_tooltip_display_item = GetDefaultTooltipDisplayItems();
    m_tooltip_plugin_item = StringSet();
    for (const auto& pi : theApp.m_plugins.GetPluginItems())
    {
        if (pi != nullptr)
            m_tooltip_plugin_item.SetStrContained(pi->GetItemId(), true);
    }
    const int prev = GetSelectedRow();
    ShowItem();
    SelectRow(prev);
}

CString CSetItemOrderDlg::GetDialogName() const
{
    return _T("SetItemOrderDlg");
}

void CSetItemOrderDlg::OnOK()
{
    if (m_display_item.IsEmpty() && m_plugin_item.data().empty())
        m_display_item.Add(TDI_UP);

    CBaseDialog::OnOK();
}
