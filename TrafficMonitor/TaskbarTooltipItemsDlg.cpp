// TaskbarTooltipItemsDlg.cpp: 实现文件
//

#include "stdafx.h"
#include "TrafficMonitor.h"
#include "TaskbarTooltipItemsDlg.h"
#include "afxdialogex.h"

IMPLEMENT_DYNAMIC(CTaskbarTooltipItemsDlg, CBaseDialog)

CTaskbarTooltipItemsDlg::CTaskbarTooltipItemsDlg(CWnd* pParent /*=nullptr*/)
    : CBaseDialog(IDD_TASKBAR_TOOLTIP_ITEMS_DIALOG, pParent)
{
    m_tooltip_display_item = GetDefaultTooltipDisplayItems();
}

CTaskbarTooltipItemsDlg::~CTaskbarTooltipItemsDlg()
{
}

void CTaskbarTooltipItemsDlg::SetTooltipDisplayItem(const DisplayItemSet& display_item)
{
    m_tooltip_display_item = display_item;
}

DisplayItemSet CTaskbarTooltipItemsDlg::GetTooltipDisplayItem() const
{
    return m_tooltip_display_item;
}

void CTaskbarTooltipItemsDlg::SetTooltipPluginDisplayItem(const StringSet& plugin_item)
{
    m_tooltip_plugin_item = plugin_item;
}

const StringSet& CTaskbarTooltipItemsDlg::GetTooltipPluginDisplayItem() const
{
    return m_tooltip_plugin_item;
}

void CTaskbarTooltipItemsDlg::DoDataExchange(CDataExchange* pDX)
{
    CBaseDialog::DoDataExchange(pDX);
    DDX_Control(pDX, IDC_LIST1, m_list_ctrl);
}

BEGIN_MESSAGE_MAP(CTaskbarTooltipItemsDlg, CBaseDialog)
    ON_BN_CLICKED(IDC_RESTORE_DEFAULT_BUTTON, &CTaskbarTooltipItemsDlg::OnBnClickedRestoreDefaultButton)
END_MESSAGE_MAP()

void CTaskbarTooltipItemsDlg::BuildItemList()
{
    m_all_items.clear();
    m_list_ctrl.ResetContent();

    auto addItem = [&](CommonDisplayItem item, const CString& label)
    {
        m_all_items.push_back(item);
        m_list_ctrl.AddString(label);
    };

    // 与悬停提示保持一致的硬件分组顺序（网络 → CPU → 内存 → 显卡 → 硬盘 → 主板 → 插件）
    addItem(TDI_TODAY_TRAFFIC, CCommon::LoadText(IDS_TRAFFIC_USED_TODAY));
    addItem(TDI_UP, CCommon::LoadText(IDS_UPLOAD));
    addItem(TDI_DOWN, CCommon::LoadText(IDS_DOWNLOAD));
    addItem(TDI_TOTAL_SPEED, CCommon::LoadText(IDS_TOTAL_NET_SPEED));

    addItem(TDI_CPU, CCommon::LoadText(IDS_CPU_USAGE));
    addItem(TDI_CPU_FREQ, CCommon::LoadText(IDS_CPU_FREQ));
#ifndef WITHOUT_TEMPERATURE
    if (theApp.m_general_data.IsHardwareEnable(HI_CPU))
        addItem(TDI_CPU_TEMP, CCommon::LoadText(IDS_CPU_TEMPERATURE));
#endif

    addItem(TDI_MEMORY, CCommon::LoadText(IDS_MEMORY_USAGE));

    addItem(TDI_GPU_USAGE, CCommon::LoadText(IDS_GPU_USAGE));
    addItem(TDI_GPU_MEMORY, CCommon::LoadText(L"TXT_VRAM"));
#ifndef WITHOUT_TEMPERATURE
    if (theApp.m_general_data.IsHardwareEnable(HI_GPU))
        addItem(TDI_GPU_TEMP, CCommon::LoadText(IDS_GPU_TEMPERATURE));
#endif

    addItem(TDI_HDD_USAGE, CCommon::LoadText(IDS_HDD_USAGE));
#ifndef WITHOUT_TEMPERATURE
    if (theApp.m_general_data.IsHardwareEnable(HI_HDD))
        addItem(TDI_HDD_TEMP, CCommon::LoadText(IDS_HDD_TEMPERATURE));
    if (theApp.m_general_data.IsHardwareEnable(HI_MBD))
        addItem(TDI_MAIN_BOARD_TEMP, CCommon::LoadText(IDS_MAINBOARD_TEMPERATURE));
#endif

    for (const auto& pi : theApp.m_plugins.GetPluginItems())
    {
        if (pi != nullptr)
            addItem(CommonDisplayItem(pi), pi->GetItemName());
    }
}

void CTaskbarTooltipItemsDlg::RefreshCheckStates()
{
    for (int i = 0; i < static_cast<int>(m_all_items.size()); ++i)
    {
        const auto& item = m_all_items[i];
        bool checked = false;
        if (item.IsPlugin())
        {
            IPluginItem* pi = item.PluginItem();
            if (pi != nullptr)
                checked = m_tooltip_plugin_item.Contains(pi->GetItemId());
        }
        else
        {
            checked = m_tooltip_display_item.Contains(item.ItemType());
        }
        m_list_ctrl.SetCheck(i, checked ? BST_CHECKED : BST_UNCHECKED);
    }
}

CString CTaskbarTooltipItemsDlg::GetDialogName() const
{
    return _T("TaskbarTooltipItemsDlg");
}

BOOL CTaskbarTooltipItemsDlg::OnInitDialog()
{
    CBaseDialog::OnInitDialog();

    SetIcon(theApp.GetMenuIcon(IDI_ITEM), FALSE);

    m_list_ctrl.SetItemHeight(0, DPI(20));
    BuildItemList();
    RefreshCheckStates();

    return TRUE;
}

void CTaskbarTooltipItemsDlg::OnBnClickedRestoreDefaultButton()
{
    m_tooltip_display_item = GetDefaultTooltipDisplayItems();
    m_tooltip_plugin_item = StringSet();
    for (const auto& pi : theApp.m_plugins.GetPluginItems())
    {
        if (pi != nullptr)
            m_tooltip_plugin_item.SetStrContained(pi->GetItemId(), true);
    }
    RefreshCheckStates();
}

void CTaskbarTooltipItemsDlg::OnOK()
{
    // 仅更新列表中展示的条目，保留未开启硬件监控而隐藏的温度项原勾选状态
    for (int i = 0; i < static_cast<int>(m_all_items.size()); ++i)
    {
        const auto& item = m_all_items[i];
        const bool checked = (m_list_ctrl.GetCheck(i) == BST_CHECKED);
        if (item.IsPlugin())
        {
            IPluginItem* pi = item.PluginItem();
            if (pi != nullptr)
                m_tooltip_plugin_item.SetStrContained(pi->GetItemId(), checked);
        }
        else
        {
            if (checked)
                m_tooltip_display_item.Add(item.ItemType());
            else
                m_tooltip_display_item.Remove(item.ItemType());
        }
    }

    CBaseDialog::OnOK();
}
