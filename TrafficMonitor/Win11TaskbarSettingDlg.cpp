// Win11TaskbarSettingDlg.cpp: 实现文件
//

#include "stdafx.h"
#include "TrafficMonitor.h"
#include "afxdialogex.h"
#include "Win11TaskbarSettingDlg.h"
#include "TaskBarDlg.h"
#include "WindowsSettingHelper.h"


// CWin11TaskbarSettingDlg 对话框

IMPLEMENT_DYNAMIC(CWin11TaskbarSettingDlg, CBaseDialog)

CWin11TaskbarSettingDlg::CWin11TaskbarSettingDlg(TaskBarSettingData& data, CWnd* pParent /*=nullptr*/)
	: CBaseDialog(IDD_WIN11_TASKBAR_SETTING_DLG, pParent)
    , m_data(data)
{

}

CWin11TaskbarSettingDlg::~CWin11TaskbarSettingDlg()
{
}

void CWin11TaskbarSettingDlg::DoDataExchange(CDataExchange* pDX)
{
    DDX_Control(pDX, IDC_WINDOW_OFFSET_TOP_EDIT, m_window_offset_top_edit);
    DDX_Control(pDX, IDC_WINDOW_OFFSET_LEFT_EDIT, m_window_offset_left_edit);
    CBaseDialog::DoDataExchange(pDX);
    DDX_Control(pDX, IDC_WIDTET_WIDTH_EDIT, m_widgets_width_edit);
    DDX_Control(pDX, IDC_AVOID_SCOPE_COMBO, m_avoid_scope_combo);
    DDX_Control(pDX, IDC_CROWDED_MODE_COMBO, m_crowded_mode_combo);
}

CString CWin11TaskbarSettingDlg::GetDialogName() const
{
    return _T("Win11TaskbarSettingDlg");
}

bool CWin11TaskbarSettingDlg::InitializeControls()
{
    RepositionTextBasedControls({
        { CtrlTextInfo::L4, IDC_VERTICAL_OFFSET_STATIC },
        { CtrlTextInfo::L3, IDC_WINDOW_OFFSET_TOP_EDIT },
        { CtrlTextInfo::L2, IDC_PIXEL_STATIC },
        { CtrlTextInfo::L4, IDC_HORIZONTAL_OFFSET_STATIC },
        { CtrlTextInfo::L3, IDC_WINDOW_OFFSET_LEFT_EDIT },
        { CtrlTextInfo::L2, IDC_PIXEL_STATIC1 },
        });
    RepositionTextBasedControls({
        { CtrlTextInfo::L4, IDC_WIDGET_WIDTH_STATIC },
        { CtrlTextInfo::L3, IDC_WIDTET_WIDTH_EDIT },
        { CtrlTextInfo::L2, IDC_PIXEL_STATIC2 },
        });

    return true;
}

void CWin11TaskbarSettingDlg::EnableDlgCtrl(UINT id, bool enable)
{
    CWnd* pCtrl = GetDlgItem(id);
    if (pCtrl != nullptr)
        pCtrl->EnableWindow(enable);
}


BEGIN_MESSAGE_MAP(CWin11TaskbarSettingDlg, CBaseDialog)
    ON_BN_CLICKED(IDC_RESTORE_DEFAULT_BUTTON, &CWin11TaskbarSettingDlg::OnBnClickedRestoreDefaultButton)
    ON_BN_CLICKED(IDC_AUTO_AVOID_OVERLAP_CHECK, &CWin11TaskbarSettingDlg::OnBnClickedAutoAvoidOverlap)
END_MESSAGE_MAP()


// CWin11TaskbarSettingDlg 消息处理程序


BOOL CWin11TaskbarSettingDlg::OnInitDialog()
{
    CBaseDialog::OnInitDialog();
    SetIcon(theApp.GetMenuIcon(IDI_TASKBAR_WINDOW), FALSE);

    EnableDlgCtrl(IDC_TASKBAR_WND_SNAP_CHECK, CTaskBarDlg::IsTaskbarCloseToIconEnable(m_data.tbar_wnd_on_left));
    CheckDlgButton(IDC_TASKBAR_WND_SNAP_CHECK, m_data.tbar_wnd_snap);
    m_window_offset_top_edit.SetRange(-20, 20);
    m_window_offset_top_edit.SetValue(m_data.window_offset_top);
    m_window_offset_left_edit.SetRange(-800, 800);
    m_window_offset_left_edit.SetValue(m_data.window_offset_left);
    CheckDlgButton(IDC_AVOID_OVERLAP_RIGHT_WIDGETS_CHECK, m_data.avoid_overlap_with_widgets);
    //EnableDlgCtrl(IDC_AVOID_OVERLAP_RIGHT_WIDGETS_CHECK, CWindowsSettingHelper::IsTaskbarWidgetsBtnShown());
    m_widgets_width_edit.SetRange(0, 300);
    m_widgets_width_edit.SetValue(m_data.taskbar_left_space_win11);
    //m_widgets_width_edit.EnableWindow(CWindowsSettingHelper::IsTaskbarWidgetsBtnShown());

    // 禁用窗口尺寸记忆，防止旧版本记住的窗口高度遮挡新增控件
    SetRememberDlgSize(false);

    CheckDlgButton(IDC_AUTO_AVOID_OVERLAP_CHECK, m_data.auto_avoid_overlap);
    m_avoid_scope_combo.ResetContent();
    m_avoid_scope_combo.AddString(theApp.m_str_table.LoadText(L"TXT_AVOID_SCOPE_AUTO").c_str());
    m_avoid_scope_combo.AddString(theApp.m_str_table.LoadText(L"TXT_AVOID_SCOPE_LEFT").c_str());
    m_avoid_scope_combo.AddString(theApp.m_str_table.LoadText(L"TXT_AVOID_SCOPE_RIGHT").c_str());
    if (m_data.auto_avoid_scope < 0 || m_data.auto_avoid_scope > 2)
        m_data.auto_avoid_scope = 0;
    m_avoid_scope_combo.SetCurSel(m_data.auto_avoid_scope);

    m_crowded_mode_combo.ResetContent();
    m_crowded_mode_combo.AddString(theApp.m_str_table.LoadText(L"TXT_CROWDED_SHRINK").c_str());
    m_crowded_mode_combo.AddString(theApp.m_str_table.LoadText(L"TXT_CROWDED_HIDE").c_str());
    if (m_data.auto_avoid_crowded_mode < 0 || m_data.auto_avoid_crowded_mode > 1)
        m_data.auto_avoid_crowded_mode = 0;
    m_crowded_mode_combo.SetCurSel(m_data.auto_avoid_crowded_mode);

    UpdateAvoidScopeEnabled();

    return TRUE;  // return TRUE unless you set the focus to a control
    // 异常: OCX 属性页应返回 FALSE
}


void CWin11TaskbarSettingDlg::OnOK()
{
    m_data.tbar_wnd_snap = (IsDlgButtonChecked(IDC_TASKBAR_WND_SNAP_CHECK) != 0);

    m_data.window_offset_top = m_window_offset_top_edit.GetValue();
    m_data.ValidWindowOffsetTop();
    m_data.window_offset_left = m_window_offset_left_edit.GetValue();
    m_data.ValidWindowOffsetLeft();

    m_data.avoid_overlap_with_widgets = (IsDlgButtonChecked(IDC_AVOID_OVERLAP_RIGHT_WIDGETS_CHECK) != 0);

    m_data.taskbar_left_space_win11 = m_widgets_width_edit.GetValue();
    if (m_data.taskbar_left_space_win11 < 0)
        m_data.taskbar_left_space_win11 = 0;
    if (m_data.taskbar_left_space_win11 > 300)
        m_data.taskbar_left_space_win11 = 300;

    m_data.auto_avoid_overlap = (IsDlgButtonChecked(IDC_AUTO_AVOID_OVERLAP_CHECK) != 0);
    int sel = m_avoid_scope_combo.GetCurSel();
    m_data.auto_avoid_scope = (sel >= 0 && sel <= 2) ? sel : 0;
    int csel = m_crowded_mode_combo.GetCurSel();
    m_data.auto_avoid_crowded_mode = (csel >= 0 && csel <= 1) ? csel : 0;

    CBaseDialog::OnOK();
}


void CWin11TaskbarSettingDlg::OnBnClickedRestoreDefaultButton()
{
    m_window_offset_top_edit.SetValue(0);
    m_window_offset_left_edit.SetValue(0);
    m_widgets_width_edit.SetValue(160);
    CheckDlgButton(IDC_AUTO_AVOID_OVERLAP_CHECK, 1);
    m_avoid_scope_combo.SetCurSel(0);
    m_crowded_mode_combo.SetCurSel(0);
    UpdateAvoidScopeEnabled();
}

void CWin11TaskbarSettingDlg::UpdateAvoidScopeEnabled()
{
    BOOL enable = (IsDlgButtonChecked(IDC_AUTO_AVOID_OVERLAP_CHECK) != 0);
    EnableDlgCtrl(IDC_AVOID_SCOPE_STATIC, enable != 0);
    EnableDlgCtrl(IDC_AVOID_SCOPE_COMBO, enable != 0);
    EnableDlgCtrl(IDC_CROWDED_MODE_STATIC, enable != 0);
    EnableDlgCtrl(IDC_CROWDED_MODE_COMBO, enable != 0);
}

void CWin11TaskbarSettingDlg::OnBnClickedAutoAvoidOverlap()
{
    UpdateAvoidScopeEnabled();
}
