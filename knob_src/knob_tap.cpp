#include <Windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <ocidl.h>
#include <winstring.h>
#include <Windows.UI.Xaml.h>
#include <xamlom.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <limits>

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;

static const CLSID CLSID_TMKnobTap =
    {0x4e5f6071, 0x8c9d, 0x4ab2, {0xbd, 0xce, 0x3f, 0x4a, 0x5b, 0x6c, 0x7d, 0x8e}};

static const wchar_t* LOG_PATH = L"C:\\Users\\Public\\Documents\\tm_knob6_log.txt";
static const wchar_t* CMD_PATH = L"C:\\Users\\Public\\Documents\\tm_knob6_cmd.txt";
static const wchar_t* DONE_PATH = L"C:\\Users\\Public\\Documents\\tm_knob6_done.txt";

static SRWLOCK g_logLock = SRWLOCK_INIT;
static HMODULE g_moduleHandle = nullptr;
static winrt::com_ptr<IXamlDiagnostics> g_diag;
static HWND g_hTaskbar = nullptr;

static void AppendLog(const std::wstring& text) {
    AcquireSRWLockExclusive(&g_logLock);
    HANDLE h = CreateFileW(LOG_PATH, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(h, &size) && size.QuadPart == 0) {
            DWORD written = 0;
            const wchar_t bom = 0xFEFF;
            WriteFile(h, &bom, sizeof(wchar_t), &written, nullptr);
        }
        DWORD written = 0;
        std::wstring line = text + L"\r\n";
        WriteFile(h, line.data(), static_cast<DWORD>(line.size() * sizeof(wchar_t)), &written, nullptr);
        CloseHandle(h);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

static std::wstring FormatHex(HRESULT hr) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"0x%08X", static_cast<unsigned int>(hr));
    return buf;
}

static void WriteDone(long long seq) {
    HANDLE h = CreateFileW(DONE_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::wstring s = L"DONE " + std::to_wstring(seq);
        DWORD written = 0;
        WriteFile(h, s.data(), static_cast<DWORD>(s.size() * sizeof(wchar_t)), &written, nullptr);
        CloseHandle(h);
    }
}

// ---------- UI 线程封送（与 v9 完全相同的稳定机制） ----------
struct CallbackItem {
    void(__stdcall* proc)(void*);
    void* param;
};
static SRWLOCK g_cbLock = SRWLOCK_INIT;
static std::map<ULONG_PTR, CallbackItem> g_callbacks;
static ULONG_PTR g_nextToken = 1;

static LRESULT CALLBACK WindowHookProc(int code, WPARAM wParam, LPARAM lParam) {
    static const UINT msg = RegisterWindowMessageW(L"TMKnob_Dispatch_Message_V1");
    if (code == HC_ACTION) {
        const CWPSTRUCT* cs = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (cs->message == msg) {
            ULONG_PTR token = static_cast<ULONG_PTR>(cs->lParam);
            CallbackItem item{nullptr, nullptr};
            AcquireSRWLockExclusive(&g_cbLock);
            auto it = g_callbacks.find(token);
            if (it != g_callbacks.end()) {
                item = it->second;
                g_callbacks.erase(it);
            }
            ReleaseSRWLockExclusive(&g_cbLock);
            if (item.proc) {
                __try { item.proc(item.param); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

static bool RunFromWindowThread(HWND hwnd, void(__stdcall* proc)(void*), void* param, DWORD timeoutMs) {
    DWORD threadId = GetWindowThreadProcessId(hwnd, nullptr);
    if (!threadId) return false;
    if (threadId == GetCurrentThreadId()) {
        try { proc(param); } catch (...) {}
        return true;
    }
    static const UINT msg = RegisterWindowMessageW(L"TMKnob_Dispatch_Message_V1");
    ULONG_PTR token = 0;
    AcquireSRWLockExclusive(&g_cbLock);
    token = g_nextToken++;
    g_callbacks[token] = CallbackItem{proc, param};
    ReleaseSRWLockExclusive(&g_cbLock);

    HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, WindowHookProc, g_moduleHandle, threadId);
    if (!hook) {
        AcquireSRWLockExclusive(&g_cbLock);
        g_callbacks.erase(token);
        ReleaseSRWLockExclusive(&g_cbLock);
        return false;
    }
    DWORD_PTR msgResult = 0;
    BOOL sent = SendMessageTimeoutW(hwnd, msg, 0, static_cast<LPARAM>(token), SMTO_ABORTIFHUNG, timeoutMs, &msgResult);
    bool alreadyExecuted = false;
    AcquireSRWLockShared(&g_cbLock);
    alreadyExecuted = (g_callbacks.find(token) == g_callbacks.end());
    ReleaseSRWLockShared(&g_cbLock);
    UnhookWindowsHookEx(hook);
    AcquireSRWLockExclusive(&g_cbLock);
    g_callbacks.erase(token);
    ReleaseSRWLockExclusive(&g_cbLock);
    return sent && alreadyExecuted;
}

static std::wstring SafeClassName(const FrameworkElement& el) {
    try { return std::wstring(winrt::get_class_name(el).c_str()); } catch (...) { return L"?"; }
}
static std::wstring SafeName(const FrameworkElement& el) {
    try {
        auto n = el.Name();
        if (n.empty()) return L"-";
        return std::wstring(n.c_str());
    } catch (...) { return L"?"; }
}

static double GetScale() {
    if (g_hTaskbar) return GetDpiForWindow(g_hTaskbar) / 96.0;
    return 2.0;
}

static void* g_mainFrameSharedPtr = nullptr; // 指向 g_ctx->frame 的地址

static void ScreenPos(const FrameworkElement& el, int& sx, int& sy, int& sw) {
    sx = sy = sw = 0;
    try {
        RECT tr{};
        if (g_hTaskbar) GetWindowRect(g_hTaskbar, &tr);
        double scale = GetScale();
        double baseX = 0;
        if (g_mainFrameSharedPtr) {
            auto& fref = *static_cast<std::shared_ptr<FrameworkElement>*>(g_mainFrameSharedPtr);
            if (fref) {
                auto ftr = (*fref).TransformToVisual(nullptr);
                auto fp0 = ftr.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
                baseX = tr.left - fp0.X * scale;
            }
        } else {
            baseX = tr.left;
        }
        auto tr1 = el.TransformToVisual(nullptr);
        auto p0 = tr1.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
        sx = (int)(baseX + p0.X * scale + 0.5);
        sy = (int)(tr.top + p0.Y * scale + 0.5);
        sw = (int)(el.ActualWidth() * scale + 0.5);
    } catch (...) {}
}

static InstanceHandle GetHandleOf(void* ins) {
    InstanceHandle h = 0;
    if (g_diag && ins) {
        g_diag->GetHandleFromIInspectable((IInspectable*)ins, &h);
    }
    return h;
}

static std::vector<InstanceHandle> g_trayHandles;
static std::vector<InstanceHandle> g_frameHandles;

struct Watcher : winrt::implements<Watcher, IVisualTreeServiceCallback2, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element, VisualMutationType mutationType) noexcept override {
        try {
            if (mutationType == Add) {
                std::wstring typeStr = element.Type ? element.Type : L"";
                if (typeStr == L"SystemTray.SystemTrayFrame") {
                    if (g_trayHandles.size() < 12) g_trayHandles.push_back(element.Handle);
                } else if (typeStr == L"Taskbar.TaskbarFrame") {
                    if (g_frameHandles.size() < 12) g_frameHandles.push_back(element.Handle);
                }
            }
        } catch (...) {}
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override { return S_OK; }
};

static FrameworkElement FindByName(const FrameworkElement& root, const std::wstring& name, int depth, int maxDepth) {
    if (!root) return nullptr;
    if (SafeName(root) == name) return root;
    if (depth >= maxDepth) return nullptr;
    int n = 0;
    try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return nullptr; }
    for (int i = 0; i < n && i < 40; ++i) {
        try {
            auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
            if (ch) {
                auto r = FindByName(ch, name, depth + 1, maxDepth);
                if (r) return r;
            }
        } catch (...) {}
    }
    return nullptr;
}

static void CollectButtons(const FrameworkElement& root, std::vector<FrameworkElement>& out, int depth) {
    if (!root || depth > 8) return;
    std::wstring cn = SafeClassName(root);
    if (cn.find(L"TaskListButton") != std::wstring::npos) {
        try {
            if (root.Visibility() == Visibility::Visible && root.ActualWidth() > 10) out.push_back(root);
        } catch (...) {}
        return;
    }
    int n = 0;
    try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return; }
    for (int i = 0; i < n && i < 50; ++i) {
        try {
            auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
            if (ch) CollectButtons(ch, out, depth + 1);
        } catch (...) {}
    }
}

struct CtxState {
    std::shared_ptr<FrameworkElement> frame;
    double trayDip = 443.5;
};
static std::shared_ptr<CtxState> g_ctx = std::make_shared<CtxState>();

static FrameworkElement GetTarget(int kind) {
    if (!g_ctx->frame || !*g_ctx->frame) return nullptr;
    FrameworkElement frame = *g_ctx->frame;
    if (kind == 0) return frame;
    if (kind == 3) {
        auto rg = FindByName(frame, L"RootGrid", 0, 4);
        if (rg) return rg;
        int nc = Media::VisualTreeHelper::GetChildrenCount(frame);
        if (nc > 0) return Media::VisualTreeHelper::GetChild(frame, 0).try_as<FrameworkElement>();
        return nullptr;
    }
    FrameworkElement rg = GetTarget(3);
    FrameworkElement rep = FindByName(frame, L"TaskbarFrameRepeater", 0, 5);
    if (!rep && rg) {
        int nr = Media::VisualTreeHelper::GetChildrenCount(rg);
        for (int j = 0; j < nr; ++j) {
            auto rc = Media::VisualTreeHelper::GetChild(rg, j).try_as<FrameworkElement>();
            if (rc && SafeClassName(rc).find(L"ItemsRepeater") != std::wstring::npos) { rep = rc; break; }
        }
    }
    if (kind == 1) return rep;
    if (kind == 2 && rep) {
        auto p = rep.Parent();
        return p ? p.try_as<FrameworkElement>() : nullptr;
    }
    if (kind == 4 && rg) {
        auto p = rg.Parent();
        return p ? p.try_as<FrameworkElement>() : nullptr;
    }
    return nullptr;
}

struct Snapshot {
    bool saved = false;
    Thickness m0{}, m1{}, m2{}, m3{}, m4{};
    double maxw1 = 0, maxw2 = 0, maxw3 = 0;
    HorizontalAlignment ha1 = HorizontalAlignment::Stretch;
    winrt::com_ptr<::IInspectable> origLayout;
    InstanceHandle layoutPropIndex = 0;
    bool hasLayoutProp = false;
};
static Snapshot g_snap;

static void SaveSnapshotOnce() {
    if (g_snap.saved) return;
    auto f0 = GetTarget(0), f1 = GetTarget(1), f2 = GetTarget(2), f3 = GetTarget(3), f4 = GetTarget(4);
    if (!f0 || !f1) return;
    try {
        g_snap.m0 = f0.Margin();
        g_snap.m1 = f1.Margin();
        g_snap.maxw1 = f1.MaxWidth();
        g_snap.ha1 = f1.HorizontalAlignment();
        if (f2) { g_snap.m2 = f2.Margin(); g_snap.maxw2 = f2.MaxWidth(); }
        if (f3) { g_snap.m3 = f3.Margin(); g_snap.maxw3 = f3.MaxWidth(); }
        if (f4) g_snap.m4 = f4.Margin();

        com_ptr<IVisualTreeService2> vts2;
        if (SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) {
            InstanceHandle rh = GetHandleOf(winrt::get_abi(f1));
            unsigned int pidx = 0;
            if (rh && SUCCEEDED(vts2->GetPropertyIndex(rh, L"Microsoft.UI.Xaml.Controls.ItemsRepeater.Layout", &pidx))) {
                g_snap.layoutPropIndex = pidx;
                g_snap.hasLayoutProp = true;
                InstanceHandle vh = 0;
                if (SUCCEEDED(vts2->GetProperty(rh, pidx, &vh)) && vh) {
                    ::IInspectable* raw = nullptr;
                    if (SUCCEEDED(g_diag->GetIInspectableFromHandle(vh, &raw)) && raw) {
                        g_snap.origLayout.attach(raw);
                    }
                }
            }
        }
        g_snap.saved = true;
        AppendLog(L"[Snap] 基线已保存: Frame M.R=" + std::to_wstring(g_snap.m0.Right) +
            L" Rep M.R=" + std::to_wstring(g_snap.m1.Right) + L" Rep.MaxW=" + std::to_wstring(g_snap.maxw1) +
            L" hasLayout=" + std::to_wstring(g_snap.hasLayoutProp ? 1 : 0));
    } catch (...) {
        AppendLog(L"[Snap] 保存基线异常");
    }
}

static void DescribeBrief(const std::wstring& tag, const FrameworkElement& el, bool showCols) {
    if (!el) {
        AppendLog(tag + L" <null>");
        return;
    }
    std::wstring s = tag + L"[" + SafeClassName(el) + L"] N=\"" + SafeName(el) + L"\"";
    try {
        s += L" ActW=" + std::to_wstring(el.ActualWidth()) + L" ActH=" + std::to_wstring(el.ActualHeight());
        double w = el.Width();
        s += L" W=" + std::to_wstring(w);
        s += L" MaxW=" + std::to_wstring(el.MaxWidth());
        auto m = el.Margin();
        wchar_t mb[120]{};
        swprintf_s(mb, L" M=(%.1f,%.1f,%.1f,%.1f)", m.Left, m.Top, m.Right, m.Bottom);
        s += mb;
        s += L" HA=" + std::to_wstring((int)el.HorizontalAlignment());
        if (el.Visibility() != Visibility::Visible) s += L" Collapsed";
        int sx = 0, sy = 0, sw = 0;
        ScreenPos(el, sx, sy, sw);
        s += L" 屏X=" + std::to_wstring(sx) + L"~" + std::to_wstring(sx + sw);
    } catch (...) {}
    AppendLog(s);
    if (showCols) {
        try {
            if (auto grid = el.try_as<Controls::Grid>()) {
                auto cols = grid.ColumnDefinitions();
                if (cols.Size() > 0) {
                    std::wstring cs = L"    列定义(" + std::to_wstring(cols.Size()) + L"): ";
                    for (uint32_t c = 0; c < cols.Size() && c < 12; ++c) {
                        auto cd = cols.GetAt(c);
                        auto gl = cd.Width();
                        wchar_t b[100]{};
                        swprintf_s(b, L"C%u(W=%.1f T=%d Act=%.1f) ", c, gl.Value, (int)gl.GridUnitType, (double)cd.ActualWidth());
                        cs += b;
                    }
                    AppendLog(cs);
                }
            }
        } catch (...) {}
    }
}

static void DumpTreeFiltered(const FrameworkElement& el, int depth, int maxDepth, int& budget) {
    if (!el || budget <= 0) return;
    --budget;
    std::wstring ind(static_cast<size_t>(depth) * 2, L' ');
    DescribeBrief(ind, el, true);
    if (depth >= maxDepth) return;
    int n = 0;
    try { n = Media::VisualTreeHelper::GetChildrenCount(el); } catch (...) { return; }
    int btnCount = 0;
    for (int i = 0; i < n && budget > 0; ++i) {
        try {
            auto ch = Media::VisualTreeHelper::GetChild(el, i).try_as<FrameworkElement>();
            if (!ch) continue;
            if (SafeClassName(ch).find(L"TaskListButton") != std::wstring::npos) {
                btnCount++;
                if (btnCount > 2) continue; // 容器树里按钮只看前2个
            }
            DumpTreeFiltered(ch, depth + 1, maxDepth, budget);
        } catch (...) {}
    }
}

static void DumpPropertyChain(InstanceHandle h, const std::wstring& label, const std::wstring& filter) {
    if (!h || !g_diag) return;
    com_ptr<IVisualTreeService> vts;
    if (FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put())))) return;
    unsigned int srcCount = 0, propCount = 0;
    PropertyChainSource* srcs = nullptr;
    PropertyChainValue* vals = nullptr;
    HRESULT hr = vts->GetPropertyValuesChain(h, &srcCount, &srcs, &propCount, &vals);
    AppendLog(L"  [属性链] " + label + L" hr=" + FormatHex(hr) + L" 共" + std::to_wstring(propCount) + L"项");
    if (FAILED(hr) || !vals) return;
    int printed = 0;
    for (unsigned int i = 0; i < propCount && printed < 60; ++i) {
        std::wstring pn = vals[i].PropertyName ? vals[i].PropertyName : L"?";
        if (filter != L"__ALL__" && !filter.empty() && pn.find(filter) == std::wstring::npos &&
            pn.find(L"Margin") == std::wstring::npos && pn.find(L"Alignment") == std::wstring::npos &&
            pn.find(L"Padding") == std::wstring::npos && pn.find(L"Column") == std::wstring::npos) {
            continue;
        }
        std::wstring val = vals[i].Value ? vals[i].Value : L"<null>";
        std::wstring vt = vals[i].ValueType ? vals[i].ValueType : L"";
        std::wstring ty = vals[i].Type ? vals[i].Type : L"";
        if (val.length() > 90) val = val.substr(0, 90) + L"...";
        std::wstring line = L"    " + pn + L" = [" + val + L"] (" + vt + L" / " + ty + L") Ovr=" + std::to_wstring(vals[i].Overridden ? 1 : 0);
        AppendLog(line);
        printed++;
    }
    // 释放（仅释放数组结构）
    if (vals) CoTaskMemFree(vals);
    if (srcs) CoTaskMemFree(srcs);
}

static void MeasureNow(const std::wstring& tag) {
    std::wstring s = L"[MEASURE " + tag + L"] ";
    auto f0 = GetTarget(0);
    auto f1 = GetTarget(1);
    if (f0) {
        auto m = f0.Margin();
        wchar_t b[120]{};
        swprintf_s(b, L"Frame(ActW=%.1f M.R=%.1f) ", f0.ActualWidth(), m.Right);
        s += b;
    }
    if (f1) {
        auto m = f1.Margin();
        wchar_t b[160]{};
        swprintf_s(b, L"Rep(ActW=%.1f M=(%.1f,%.1f,%.1f,%.1f) HA=%d) ", f1.ActualWidth(), m.Left, m.Top, m.Right, m.Bottom, (int)f1.HorizontalAlignment());
        s += b;
    }
    if (f0) {
        std::vector<FrameworkElement> btns;
        CollectButtons(f0, btns, 0);
        int minL = 999999, maxR = 0;
        s += L"按钮(" + std::to_wstring(btns.size()) + L"): ";
        int shown = 0;
        for (auto& b : btns) {
            int sx, sy, sw;
            ScreenPos(b, sx, sy, sw);
            if (sx < minL) minL = sx;
            if (sx + sw > maxR) maxR = sx + sw;
            if (shown < 16) {
                s += std::to_wstring(sx) + L"~" + std::to_wstring(sx + sw) + L" ";
            }
            shown++;
        }
        s += L"| 范围=" + std::to_wstring(minL) + L"~" + std::to_wstring(maxR);
    }
    AppendLog(s);
}

static void FullDump() {
    MeasureNow(L"DUMP");
    SaveSnapshotOnce();
    auto f0 = GetTarget(0);
    if (f0) {
        AppendLog(L"===== 主 TaskbarFrame 容器树（深度4，仅前2按钮） =====");
        int budget = 160;
        DumpTreeFiltered(f0, 0, 4, budget);
    }
    auto f1 = GetTarget(1);
    if (f1) {
        com_ptr<IVisualTreeService> vts;
        com_ptr<IVisualTreeService2> vts2;
        if (SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put()))) && SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) {
            InstanceHandle rh = GetHandleOf(winrt::get_abi(f1));
            unsigned int pidx = 0;
            HRESULT hrIdx = vts2->GetPropertyIndex(rh, L"Layout", &pidx);
            AppendLog(L"Repeater Layout propIdx hr=" + FormatHex(hrIdx) + L" idx=" + std::to_wstring(pidx));
            if (SUCCEEDED(hrIdx)) {
                InstanceHandle vh = 0;
                HRESULT hrGet = vts2->GetProperty(rh, pidx, &vh);
                AppendLog(L"GetProperty(Layout) hr=" + FormatHex(hrGet) + L" valHandle=" + std::to_wstring((unsigned long long)vh));
                if (SUCCEEDED(hrGet) && vh) {
                    ::IInspectable* raw = nullptr;
                    if (SUCCEEDED(g_diag->GetIInspectableFromHandle(vh, &raw)) && raw) {
                        com_ptr<::IInspectable> ins;
                        ins.attach(raw);
                        HSTRING hstr = nullptr;
                        if (SUCCEEDED(ins->GetRuntimeClassName(&hstr)) && hstr) {
                            UINT32 len = 0;
                            const wchar_t* buf = WindowsGetStringRawBuffer(hstr, &len);
                            std::wstring cls(buf ? buf : L"", len);
                            WindowsDeleteString(hstr);
                            AppendLog(L"Layout 真实类全名 = " + cls);
                        }
                        AppendLog(L"Layout 对象 InstanceHandle=" + std::to_wstring((unsigned long long)vh));
                        DumpPropertyChain(vh, L"Layout 属性", L"");
                    }
                }
            }
            // 前3个按钮属性链
            std::vector<FrameworkElement> btns;
            CollectButtons(f0, btns, 0);
            for (size_t i = 0; i < btns.size() && i < 3; ++i) {
                InstanceHandle bh = GetHandleOf(winrt::get_abi(btns[i]));
                DumpPropertyChain(bh, L"按钮#" + std::to_wstring(i), L"Width");
            }
        }
    }
}

static bool SetPropOnHandleEx(InstanceHandle h, const std::wstring& clsHint, const std::wstring& propName, const std::wstring& typeName, const std::wstring& valStr, bool verbose);

static void RestoreAll() {
    if (!g_snap.saved) { AppendLog(L"RESTORE: 未保存基线"); return; }
    auto f0 = GetTarget(0), f1 = GetTarget(1), f2 = GetTarget(2), f3 = GetTarget(3), f4 = GetTarget(4);
    try {
        if (f0) f0.Margin(g_snap.m0);
        if (f1) { f1.Margin(g_snap.m1); f1.MaxWidth(g_snap.maxw1); f1.HorizontalAlignment(g_snap.ha1); }
        if (f2) { f2.Margin(g_snap.m2); f2.MaxWidth(g_snap.maxw2); }
        if (f3) { f3.Margin(g_snap.m3); f3.MaxWidth(g_snap.maxw3); }
        if (f4) f4.Margin(g_snap.m4);
        if (f1 && g_snap.hasLayoutProp && g_snap.origLayout) {
            com_ptr<IVisualTreeService> vts;
            if (SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put())))) {
                InstanceHandle rh = GetHandleOf(winrt::get_abi(f1));
                InstanceHandle vh = 0;
                g_diag->GetHandleFromIInspectable((IInspectable*)g_snap.origLayout.get(), &vh);
                HRESULT hrs = vts->SetProperty(rh, vh, static_cast<unsigned int>(g_snap.layoutPropIndex));
                AppendLog(L"RESTORE Layout SetProperty hr=" + FormatHex(hrs));
            }
        }
        if (f1) {
            SetPropOnHandleEx(GetHandleOf(winrt::get_abi(f1)), L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"MaxWidth", L"clear", L"", false);
        }
        auto fMain = GetTarget(0);
        if (fMain) {
            std::vector<FrameworkElement> btns;
            CollectButtons(fMain, btns, 0);
            for (auto& b : btns) {
                if (SafeClassName(b) == L"Taskbar.TaskListButton") {
                    SetPropOnHandleEx(GetHandleOf(winrt::get_abi(b)), L"Taskbar.TaskListButton", L"MaxWidth", L"clear", L"", false);
                    SetPropOnHandleEx(GetHandleOf(winrt::get_abi(b)), L"Taskbar.TaskListButton", L"Width", L"clear", L"", false);
                }
            }
        }
    } catch (...) { AppendLog(L"RESTORE 异常"); }
}

static void ApplyMarginCmd(int kind, double L, double T, double R, double B) {
    auto el = GetTarget(kind);
    if (!el) { AppendLog(L"MARGIN 目标为空 kind=" + std::to_wstring(kind)); return; }
    Thickness m = el.Margin();
    if (L > -99990) m.Left = (float)L;
    if (T > -99990) m.Top = (float)T;
    if (R > -99990) m.Right = (float)R;
    if (B > -99990) m.Bottom = (float)B;
    el.Margin(m);
}

static void ApplyMaxWCmd(int kind, double val) {
    auto el = GetTarget(kind);
    if (!el) { AppendLog(L"MAXW 目标为空"); return; }
    el.MaxWidth(val);
}

static void ApplyHAlignCmd(int kind, int val) {
    auto el = GetTarget(kind);
    if (!el) { AppendLog(L"HALIGN 目标为空"); return; }
    el.HorizontalAlignment(static_cast<HorizontalAlignment>(val));
}

static void ApplyLayoutStack(const std::wstring& typeName, const std::wstring& orientStr) {
    auto f1 = GetTarget(1);
    if (!f1) { AppendLog(L"LAYOUT Repeater 为空"); return; }
    com_ptr<IVisualTreeService> vts;
    com_ptr<IVisualTreeService2> vts2;
    if (FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put()))) || FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) {
        AppendLog(L"LAYOUT QI vts 失败");
        return;
    }
    BSTR bt = SysAllocString(typeName.c_str());
    BSTR bv = SysAllocString(L"");
    InstanceHandle lh = 0;
    HRESULT hrc = vts->CreateInstance(bt, bv, &lh);
    SysFreeString(bt); SysFreeString(bv);
    AppendLog(L"LAYOUT CreateInstance(" + typeName + L") hr=" + FormatHex(hrc) + L" h=" + std::to_wstring((unsigned long long)lh));
    if (FAILED(hrc) || !lh) return;

    // 设 Orientation
    com_ptr<IVisualTreeService2> vts2o;
    g_diag->QueryInterface(IID_PPV_ARGS(vts2o.put()));
    unsigned int oidx = 0;
    if (vts2o && SUCCEEDED(vts2o->GetPropertyIndex(lh, L"Orientation", &oidx))) {
        BSTR otn = SysAllocString(L"Orientation");
        BSTR ovl = SysAllocString(orientStr.c_str());
        InstanceHandle oh = 0;
        HRESULT hroc = vts->CreateInstance(otn, ovl, &oh);
        SysFreeString(otn); SysFreeString(ovl);
        AppendLog(L"LAYOUT CreateInstance(Orientation) hr=" + FormatHex(hroc) + L" h=" + std::to_wstring((unsigned long long)oh));
        if (SUCCEEDED(hroc) && oh) {
            HRESULT hros = vts->SetProperty(lh, oh, oidx);
            AppendLog(L"LAYOUT SetProperty(Orientation) hr=" + FormatHex(hros));
        }
    }

    InstanceHandle rh = GetHandleOf(winrt::get_abi(f1));
    com_ptr<IVisualTreeService2> vts2l;
    g_diag->QueryInterface(IID_PPV_ARGS(vts2l.put()));
    unsigned int lidx = 0;
    if (vts2l && SUCCEEDED(vts2l->GetPropertyIndex(rh, L"Layout", &lidx))) {
        HRESULT hrset = vts->SetProperty(rh, lh, lidx);
        AppendLog(L"LAYOUT SetProperty(Repeater.Layout) hr=" + FormatHex(hrset));
    }
}

struct CmdParam {
    long long seq;
    int op;
    int kind;
    double a, b, c, d;
    std::wstring s1, s2, s3;
};

static void __stdcall OnUiCommand(void* p);

static InstanceHandle GetRepeaterLayoutHandle();

static std::wstring ReadHandleValStr(InstanceHandle vh) {
    if (!vh || !g_diag) return L"<null>";
    ::IInspectable* raw = nullptr;
    if (FAILED(g_diag->GetIInspectableFromHandle(vh, &raw)) || !raw) return L"<err>";
    winrt::com_ptr<::IInspectable> ins; ins.attach(raw);
    // 先拿运行时类名（值类型装箱后类名包含类型信息，数值通过 IStringable 或已知接口读）
    try {
        winrt::com_ptr<winrt::Windows::Foundation::IStringable> istr;
        if (SUCCEEDED(ins->QueryInterface(IID_PPV_ARGS(istr.put()))) && istr) {
            hstring hs = istr->ToString();
            std::wstring s = std::wstring(hs.c_str());
            if (s != L"" && s.rfind(L"Windows.", 0) != 0 && s.rfind(L"Microsoft.", 0) != 0 && s.rfind(L"Taskbar.", 0) != 0) return s;
        }
    } catch (...) {}
    // 拆箱基本类型：IBox 在 WinRT 中接口 IID 规则不同，改用 WindowsRuntimeMarshal 太复杂；
    // 使用 IPropertyValue (Windows.Foundation.IPropertyValue) —— WinRT 所有装箱值类型都实现 IPropertyValue！
    try {
        // IID_IPropertyValue = {4BD682DD-7554-40E9-9A9B-82654EDE7E62}
        IID iidPropVal = {0x4BD682DD, 0x7554, 0x40E9, {0x9A, 0x9B, 0x82, 0x65, 0x4E, 0xDE, 0x7E, 0x62}};
        struct IPropValVTable : public ::IInspectable {
            HRESULT (STDMETHODCALLTYPE *get_Type)(void* This, int* type);
            HRESULT (STDMETHODCALLTYPE *get_IsNumericScalar)(void* This, BOOL* val);
            HRESULT (STDMETHODCALLTYPE *GetUInt8)(void* This, uint8_t* val);
            HRESULT (STDMETHODCALLTYPE *GetInt16)(void* This, int16_t* val);
            HRESULT (STDMETHODCALLTYPE *GetUInt16)(void* This, uint16_t* val);
            HRESULT (STDMETHODCALLTYPE *GetInt32)(void* This, int32_t* val);
            HRESULT (STDMETHODCALLTYPE *GetUInt32)(void* This, uint32_t* val);
            HRESULT (STDMETHODCALLTYPE *GetInt64)(void* This, int64_t* val);
            HRESULT (STDMETHODCALLTYPE *GetUInt64)(void* This, uint64_t* val);
            HRESULT (STDMETHODCALLTYPE *GetSingle)(void* This, float* val);
            HRESULT (STDMETHODCALLTYPE *GetDouble)(void* This, double* val);
            HRESULT (STDMETHODCALLTYPE *GetChar16)(void* This, wchar_t* val);
            HRESULT (STDMETHODCALLTYPE *GetBoolean)(void* This, BOOL* val);
            HRESULT (STDMETHODCALLTYPE *GetString)(void* This, HSTRING* val);
        };
        struct IPropVal : public ::IUnknown {
            virtual HRESULT __stdcall QueryInterface(REFIID riid, void** ppv) = 0;
            virtual ULONG __stdcall AddRef() = 0;
            virtual ULONG __stdcall Release() = 0;
            virtual HRESULT __stdcall GetIids(unsigned long*, IID**) = 0;
            virtual HRESULT __stdcall GetRuntimeClassName(HSTRING*) = 0;
            virtual HRESULT __stdcall GetTrustLevel(int*) = 0;
            HRESULT (STDMETHODCALLTYPE *get_Type)(IPropVal*, int*);
            HRESULT (STDMETHODCALLTYPE *get_IsNumericScalar)(IPropVal*, BOOL*);
            HRESULT (STDMETHODCALLTYPE *GetUInt8)(IPropVal*, uint8_t*);
            HRESULT (STDMETHODCALLTYPE *GetInt16)(IPropVal*, int16_t*);
            HRESULT (STDMETHODCALLTYPE *GetUInt16)(IPropVal*, uint16_t*);
            HRESULT (STDMETHODCALLTYPE *GetInt32)(IPropVal*, int32_t*);
            HRESULT (STDMETHODCALLTYPE *GetUInt32)(IPropVal*, uint32_t*);
            HRESULT (STDMETHODCALLTYPE *GetInt64)(IPropVal*, int64_t*);
            HRESULT (STDMETHODCALLTYPE *GetUInt64)(IPropVal*, uint64_t*);
            HRESULT (STDMETHODCALLTYPE *GetSingle)(IPropVal*, float*);
            HRESULT (STDMETHODCALLTYPE *GetDouble)(IPropVal*, double*);
            HRESULT (STDMETHODCALLTYPE *GetChar16)(IPropVal*, wchar_t*);
            HRESULT (STDMETHODCALLTYPE *GetBoolean)(IPropVal*, BOOL*);
            HRESULT (STDMETHODCALLTYPE *GetString)(IPropVal*, HSTRING*);
        };
        IPropVal* pv = nullptr;
        if (SUCCEEDED(ins->QueryInterface(iidPropVal, (void**)&pv)) && pv) {
            int vt = 0;
            pv->get_Type(pv, &vt);
            std::wstring res;
            // PropertyType: Empty=0,UInt8=1,Int16=2,UInt16=3,Int32=4,UInt32=5,Int64=6,UInt64=7,Single=8,Double=9,Char16=10,Boolean=11,String=12
            if (vt == 11) { BOOL b=0; pv->GetBoolean(pv,&b); res = b ? L"true" : L"false"; }
            else if (vt == 1) { uint8_t v=0; pv->GetUInt8(pv,&v); res = std::to_wstring(v); }
            else if (vt == 2) { int16_t v=0; pv->GetInt16(pv,&v); res = std::to_wstring(v); }
            else if (vt == 3) { uint16_t v=0; pv->GetUInt16(pv,&v); res = std::to_wstring(v); }
            else if (vt == 4) { int32_t v=0; pv->GetInt32(pv,&v); res = std::to_wstring(v); }
            else if (vt == 5) { uint32_t v=0; pv->GetUInt32(pv,&v); res = std::to_wstring(v); }
            else if (vt == 6) { int64_t v=0; pv->GetInt64(pv,&v); res = std::to_wstring(v); }
            else if (vt == 7) { uint64_t v=0; pv->GetUInt64(pv,&v); res = std::to_wstring(v); }
            else if (vt == 8) { float f=0; pv->GetSingle(pv,&f); res = std::to_wstring(f); }
            else if (vt == 9) { double d=0; pv->GetDouble(pv,&d); res = std::to_wstring(d); }
            else if (vt == 12) { HSTRING hs=nullptr; if (SUCCEEDED(pv->GetString(pv,&hs)) && hs) { res = WindowsGetStringRawBuffer(hs,nullptr); WindowsDeleteString(hs); } }
            else { res = L"type" + std::to_wstring(vt); }
            pv->Release();
            return res;
        }
    } catch (...) {}
    return L"<obj>";
}

static void ScanAllPropertiesOnObject(const std::wstring& tag) {
    InstanceHandle lh = GetRepeaterLayoutHandle();
    AppendLog(L"=== ScanProps [" + tag + L"] layoutHandle=" + std::to_wstring((unsigned long long)lh) + L" ===");
    if (!lh || !g_diag) return;
    com_ptr<IVisualTreeService2> vts2;
    if (FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) return;
    int hit = 0;
    // 扫描 0~2600 索引，过滤掉系统已知无关的通用属性（宽度、Margin 等前面已知的索引很少在这区间，直接全试）
    for (unsigned int idx = 1; idx < 2600; ++idx) {
        InstanceHandle vh = 0;
        HRESULT hr = vts2->GetProperty(lh, idx, &vh);
        if (SUCCEEDED(hr) && vh != 0) {
            std::wstring valStr = ReadHandleValStr(vh);
            if (valStr != L"<obj>" && valStr != L"<null>" && valStr != L"<err>" && valStr != L"type0") {
                AppendLog(L"[SCAN " + tag + L"] idx=" + std::to_wstring(idx) + L" val=" + valStr);
                hit++;
            }
        }
    }
    AppendLog(L"=== ScanProps [" + tag + L"] 结束，非空属性数=" + std::to_wstring(hit) + L" ===");
}

static void DumpHierarchyExact() {
    auto f0 = GetTarget(0);
    if (!f0) { AppendLog(L"DumpHierarchyExact 无 Frame"); return; }
    int sx, sy, sw;
    ScreenPos(f0, sx, sy, sw);
    AppendLog(L"[H] Frame X=" + std::to_wstring(sx) + L" W=" + std::to_wstring(sw) + L" ActW=" + std::to_wstring(f0.ActualWidth()));
    auto dumpOne = [&](const wchar_t* label, const FrameworkElement& el) {
        if (!el) return;
        int x, y, w; ScreenPos(el, x, y, w);
        AppendLog(L"[H] " + std::wstring(label) + L" (" + SafeClassName(el) + L" name=" + SafeName(el) + L") X=" + std::to_wstring(x) + L" W=" + std::to_wstring(w) + L" HA=" + std::to_wstring((int)el.HorizontalAlignment()) + L" Margin=" + std::to_wstring(el.Margin().Left) + L"," + std::to_wstring(el.Margin().Right));
    };
    auto rep = FindByName(f0, L"TaskbarFrameRepeater", 0, 5);
    if (rep) {
        dumpOne(L"Repeater", rep);
        auto p = rep.Parent();
        if (p) {
            try {
                FrameworkElement pfe = p.as<FrameworkElement>();
                dumpOne(L"Repeater父", pfe);
                auto gp = p.Parent();
                if (gp) {
                    try { FrameworkElement gfe = gp.as<FrameworkElement>(); dumpOne(L"Repeater祖父", gfe); } catch (...) {}
                }
            } catch (...) {}
        }
        // 打印 Repeater 所有在屏（sx > -5000 且 sx < 5000）的子项
        std::vector<FrameworkElement> btns;
        CollectButtons(f0, btns, 0);
        for (size_t i = 0; i < btns.size(); ++i) {
            int x, y, w; ScreenPos(btns[i], x, y, w);
            if (x > -5000 && x < 5000) {
                AppendLog(L"[H] 可见项#" + std::to_wstring(i) + L" " + SafeClassName(btns[i]) + L" name=" + SafeName(btns[i]) + L" X=" + std::to_wstring(x) + L" W=" + std::to_wstring(w));
            }
        }
    }
    // 同时找托盘位置：遍历 Frame 根父级的子孙里类名含 SystemTray / SystemTrayFrame 的元素
    auto rootP = f0.Parent();
    for (int depth = 0; depth < 4 && rootP; ++depth) {
        try { rootP = rootP.Parent(); } catch (...) { rootP = nullptr; }
        if (!rootP) break;
        // 用 XamlRoot 的 Content 更稳妥，但这里沿父链找兄弟节点
    }
}
static std::vector<unsigned int> FindPropIndices(InstanceHandle h, const std::wstring& propName, const std::wstring& clsNameHint) {
    std::vector<unsigned int> idxList;
    com_ptr<IVisualTreeService> vts;
    com_ptr<IVisualTreeService2> vts2;
    if (FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put()))) || FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) return idxList;

    // 1. 尝试不同全名格式的 GetPropertyIndex
    std::vector<std::wstring> candidates = {
        clsNameHint + L"." + propName,
        propName,
        L"Windows.UI.Xaml.FrameworkElement." + propName,
        L"Windows.UI.Xaml.Controls.Control." + propName,
        L"Windows.UI.Xaml.DependencyObject." + propName,
        L"Microsoft.UI.Xaml.Controls.ItemsRepeater." + propName
    };
    for (auto& cn : candidates) {
        unsigned int idx = 0;
        HRESULT hr = vts2->GetPropertyIndex(h, cn.c_str(), &idx);
        AppendLog(L"  GetPropertyIndex(\"" + cn + L"\") hr=" + FormatHex(hr) + L" idx=" + std::to_wstring(idx));
        if (SUCCEEDED(hr) && idx != 0) {
            idxList.push_back(idx);
        }
    }

    // 2. 从属性链里找同名属性的 Index（去重）
    unsigned int srcCount = 0, propCount = 0;
    PropertyChainSource* srcs = nullptr;
    PropertyChainValue* vals = nullptr;
    if (SUCCEEDED(vts->GetPropertyValuesChain(h, &srcCount, &srcs, &propCount, &vals)) && vals) {
        for (unsigned int i = 0; i < propCount; ++i) {
            std::wstring pn = vals[i].PropertyName ? vals[i].PropertyName : L"";
            if (pn == propName) {
                AppendLog(L"  [属性链匹配] " + pn + L" Index=" + std::to_wstring(vals[i].Index) + L" ChainIdx=" + std::to_wstring(vals[i].PropertyChainIndex) + L" Val=" + (vals[i].Value ? vals[i].Value : L"") + L" Ovr=" + std::to_wstring(vals[i].Overridden));
                bool exists = false;
                for (auto v : idxList) if (v == vals[i].Index) exists = true;
                if (!exists && vals[i].Index != 0) idxList.push_back(vals[i].Index);
            }
        }
        CoTaskMemFree(vals);
    }
    if (srcs) CoTaskMemFree(srcs);
    return idxList;
}

static std::wstring ReplaceUnder(const std::wstring& s) {
    std::wstring r = s;
    for (auto& c : r) if (c == L'_') c = L' ';
    return r;
}

static bool SetPropOnHandleEx(InstanceHandle h, const std::wstring& clsHint, const std::wstring& propName, const std::wstring& typeName, const std::wstring& valStr, bool verbose) {
    if (!h) return false;
    com_ptr<IVisualTreeService> vts;
    if (FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put())))) return false;

    std::vector<unsigned int> idxs;
    com_ptr<IVisualTreeService2> vts2;
    if (SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) {
        unsigned int idx = 0;
        if (SUCCEEDED(vts2->GetPropertyIndex(h, (clsHint + L"." + propName).c_str(), &idx)) && idx != 0) idxs.push_back(idx);
    }
    if (idxs.empty() && verbose) idxs = FindPropIndices(h, propName, clsHint);

    InstanceHandle valHandle = 0;
    bool isClear = (typeName == L"clear");
    if (!isClear) {
        BSTR bt = SysAllocString(typeName.c_str());
        BSTR bv = (valStr == L"~") ? nullptr : SysAllocString(valStr.c_str());
        HRESULT hrc = vts->CreateInstance(bt, bv, &valHandle);
        SysFreeString(bt); if (bv) SysFreeString(bv);
        if (verbose) AppendLog(L"  CreateInstance(" + typeName + L") hr=" + FormatHex(hrc));
        if (FAILED(hrc) || !valHandle) return false;
    }

    bool anyOk = false;
    for (auto idx : idxs) {
        HRESULT hrs = isClear ? vts->ClearProperty(h, idx) : vts->SetProperty(h, valHandle, idx);
        if (verbose) AppendLog(L"  prop=" + propName + L" idx=" + std::to_wstring(idx) + L" hr=" + FormatHex(hrs));
        if (SUCCEEDED(hrs)) anyOk = true;
    }
    return anyOk;
}

static bool SetPropOnHandle(InstanceHandle h, const std::wstring& clsHint, const std::wstring& propName, const std::wstring& typeName, const std::wstring& valStr) {
    return SetPropOnHandleEx(h, clsHint, propName, typeName, valStr, true);
}

static InstanceHandle GetRepeaterLayoutHandle() {
    auto f1 = GetTarget(1);
    if (!f1) return 0;
    com_ptr<IVisualTreeService2> vts2;
    if (FAILED(g_diag->QueryInterface(IID_PPV_ARGS(vts2.put())))) return 0;
    InstanceHandle rh = GetHandleOf(winrt::get_abi(f1));
    unsigned int pidx = 0;
    // 先尝试 GetPropertyIndex 读 handle（注意只有 GetProperty 才返回 InstanceHandle）
    std::vector<std::wstring> cands = {L"Microsoft.UI.Xaml.Controls.ItemsRepeater.Layout", L"Layout"};
    for (auto& cn : cands) {
        if (SUCCEEDED(vts2->GetPropertyIndex(rh, cn.c_str(), &pidx))) {
            InstanceHandle vh = 0;
            if (SUCCEEDED(vts2->GetProperty(rh, pidx, &vh)) && vh) return vh;
        }
    }
    // fallback：用属性链找 Layout 的 Index 再 GetProperty 试
    com_ptr<IVisualTreeService> vts;
    if (SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put())))) {
        unsigned int srcCount = 0, propCount = 0;
        PropertyChainSource* srcs = nullptr;
        PropertyChainValue* vals = nullptr;
        if (SUCCEEDED(vts->GetPropertyValuesChain(rh, &srcCount, &srcs, &propCount, &vals)) && vals) {
            for (unsigned int i = 0; i < propCount; ++i) {
                std::wstring pn = vals[i].PropertyName ? vals[i].PropertyName : L"";
                if (pn == L"Layout") {
                    InstanceHandle vh = 0;
                    if (SUCCEEDED(vts2->GetProperty(rh, vals[i].Index, &vh)) && vh) {
                        CoTaskMemFree(vals); if (srcs) CoTaskMemFree(srcs);
                        return vh;
                    }
                }
            }
            CoTaskMemFree(vals);
        }
        if (srcs) CoTaskMemFree(srcs);
    }
    return 0;
}

static void InspectLayoutObject() {
    InstanceHandle lh = GetRepeaterLayoutHandle();
    AppendLog(L"InspectLayoutObject: layoutHandle=" + std::to_wstring((unsigned long long)lh));
    if (!lh || !g_diag) return;
    ::IInspectable* raw = nullptr;
    if (SUCCEEDED(g_diag->GetIInspectableFromHandle(lh, &raw)) && raw) {
        com_ptr<::IInspectable> ins; ins.attach(raw);
        HSTRING hstr = nullptr;
        if (SUCCEEDED(ins->GetRuntimeClassName(&hstr)) && hstr) {
            UINT32 len = 0;
            const wchar_t* buf = WindowsGetStringRawBuffer(hstr, &len);
            std::wstring cls(buf ? buf : L"", len);
            WindowsDeleteString(hstr);
            AppendLog(L"Layout 类全名 = " + cls);
        }
    }
    // 打印 Layout 的非系统前缀属性（含 Index）
    com_ptr<IVisualTreeService> vts;
    if (SUCCEEDED(g_diag->QueryInterface(IID_PPV_ARGS(vts.put())))) {
        unsigned int srcCount = 0, propCount = 0;
        PropertyChainSource* srcs = nullptr;
        PropertyChainValue* vals = nullptr;
        if (SUCCEEDED(vts->GetPropertyValuesChain(lh, &srcCount, &srcs, &propCount, &vals)) && vals) {
            int cnt = 0;
            for (unsigned int i = 0; i < propCount && cnt < 60; ++i) {
                std::wstring pn = vals[i].PropertyName ? vals[i].PropertyName : L"?";
                if (pn.rfind(L"Automation", 0) == 0 || pn.rfind(L"Typography", 0) == 0 || pn.rfind(L"ToolTip", 0) == 0 || pn.rfind(L"Focus", 0) == 0 || pn.rfind(L"Keyboard", 0) == 0 || pn.rfind(L"Access", 0) == 0) continue;
                std::wstring val = vals[i].Value ? vals[i].Value : L"<null>";
                std::wstring vt = vals[i].ValueType ? vals[i].ValueType : L"";
                AppendLog(L"  [L] " + pn + L" = " + val + L" (" + vt + L") idx=" + std::to_wstring(vals[i].Index) + L" ovr=" + std::to_wstring(vals[i].Overridden));
                cnt++;
            }
            CoTaskMemFree(vals);
        }
        if (srcs) CoTaskMemFree(srcs);
    }
}

static void BatchButtonProp(const std::wstring& propName, const std::wstring& typeName, const std::wstring& valStr) {
    auto f0 = GetTarget(0);
    if (!f0) { AppendLog(L"BatchButtonProp 无主 Frame"); return; }
    std::vector<FrameworkElement> btns;
    CollectButtons(f0, btns, 0);
    int okCount = 0, tried = 0;
    for (size_t i = 0; i < btns.size(); ++i) {
        std::wstring cn = SafeClassName(btns[i]);
        if (cn != L"Taskbar.TaskListButton") continue; // 只改应用按钮，不动开始按钮
        InstanceHandle bh = GetHandleOf(winrt::get_abi(btns[i]));
        if (SetPropOnHandleEx(bh, cn, propName, typeName, valStr, tried == 0)) okCount++;
        tried++;
    }
    AppendLog(L"BatchButtonProp 完成，目标=" + std::to_wstring(tried) + L" 成功=" + std::to_wstring(okCount));
}

static void __stdcall OnUiCommand(void* p) {
    auto* cp = static_cast<CmdParam*>(p);
    try {
        SaveSnapshotOnce();
        switch (cp->op) {
            case 0: FullDump(); break;
            case 1: RestoreAll(); break;
            case 2: ApplyMarginCmd(cp->kind, cp->a, cp->b, cp->c, cp->d); break;
            case 3: ApplyMaxWCmd(cp->kind, cp->a); break;
            case 4: ApplyHAlignCmd(cp->kind, (int)cp->a); break;
            case 5: ApplyLayoutStack(cp->s1, cp->s2); break;
            case 6: break; // 仅 MEASURE
            case 40: {
                // 容器对象设置属性；kind=5 表示 Repeater 的 Layout 对象
                if (cp->kind == 5) {
                    InstanceHandle lh = GetRepeaterLayoutHandle();
                    std::wstring clsHint = L"Microsoft.UI.Xaml.Controls.UniformGridLayout";
                    SetPropOnHandle(lh, clsHint, cp->s1, cp->s2, ReplaceUnder(cp->s3));
                } else {
                    auto el = GetTarget(cp->kind);
                    if (el) {
                        SetPropOnHandle(GetHandleOf(winrt::get_abi(el)), SafeClassName(el), cp->s1, cp->s2, ReplaceUnder(cp->s3));
                    } else {
                        AppendLog(L"op40 目标为空 kind=" + std::to_wstring(cp->kind));
                    }
                }
                break;
            }
            case 41: {
                BatchButtonProp(cp->s1, cp->s2, ReplaceUnder(cp->s3));
                break;
            }
            case 42: {
                InspectLayoutObject();
                break;
            }
            case 50: {
                DumpHierarchyExact();
                break;
            }
            case 51: {
                ScanAllPropertiesOnObject(cp->s1);
                break;
            }
        }
        MeasureNow(L"seq=" + std::to_wstring(cp->seq));
    } catch (...) {
        AppendLog(L"OnUiCommand 异常");
    }
}

static std::vector<std::wstring> SplitWs(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    std::wstringstream ss(s);
    while (ss >> cur) out.push_back(cur);
    return out;
}

static std::wstring ReadWholeFile(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    DWORD sz = GetFileSize(h, nullptr);
    if (sz == INVALID_FILE_SIZE || sz > 65536 || sz < 2) { CloseHandle(h); return L""; }
    std::wstring buf;
    buf.resize(sz / 2);
    DWORD rd = 0;
    BOOL ok = ReadFile(h, &buf[0], sz, &rd, nullptr);
    CloseHandle(h);
    if (!ok) return L"";
    buf.resize(rd / 2);
    if (!buf.empty() && buf[0] == 0xFEFF) buf.erase(0, 1);
    return buf;
}

static bool SafeConvertHandleToFE(InstanceHandle h, FrameworkElement& outFe) {
    if (!g_diag || !h) return false;
    ::IInspectable* raw = nullptr;
    HRESULT hr = g_diag->GetIInspectableFromHandle(h, &raw);
    if (FAILED(hr) || !raw) return false;
    winrt::com_ptr<::IInspectable> ins;
    ins.attach(raw);
    void* abi = nullptr;
    HRESULT qhr = ins->QueryInterface(winrt::guid_of<FrameworkElement>(), &abi);
    if (FAILED(qhr) || !abi) return false;
    outFe = FrameworkElement{abi, take_ownership_from_abi};
    return true;
}

static double SafeGetActW(FrameworkElement fe) {
    try { return fe ? fe.ActualWidth() : 0.0; } catch (...) { return 0.0; }
}

static void DoLocateFrame() {
    AppendLog(L"[Locate] 开始定位 frameHandles=" + std::to_wstring(g_frameHandles.size()) + L" trayHandles=" + std::to_wstring(g_trayHandles.size()));
    double maxTrayW = 0;
    for (auto hT : g_trayHandles) {
        FrameworkElement tFe{nullptr};
        if (SafeConvertHandleToFE(hT, tFe)) {
            double w = SafeGetActW(tFe);
            if (w > maxTrayW) maxTrayW = w;
        }
    }
    if (maxTrayW > 50) g_ctx->trayDip = maxTrayW;

    double bestW = 0;
    for (size_t i = 0; i < g_frameHandles.size(); ++i) {
        FrameworkElement fe{nullptr};
        if (!SafeConvertHandleToFE(g_frameHandles[i], fe)) {
            AppendLog(L"[Locate] frame#" + std::to_wstring(i) + L" 转 FE 失败");
            continue;
        }
        double w = SafeGetActW(fe);
        auto rep = FindByName(fe, L"TaskbarFrameRepeater", 0, 5);
        bool hasRep = (rep != nullptr);
        int sx = 0, sy = 0, sw = 0;
        ScreenPos(fe, sx, sy, sw);
        AppendLog(L"[Locate] 候选 frame#" + std::to_wstring(i) + L" ActW=" + std::to_wstring(w) + L" 屏X=" + std::to_wstring(sx) + L" 含Repeater=" + std::to_wstring(hasRep ? 1 : 0));
        if (hasRep && w > bestW) {
            bestW = w;
            g_ctx->frame = std::make_shared<FrameworkElement>(fe);
            g_mainFrameSharedPtr = &g_ctx->frame;
        }
    }
    AppendLog(L"[Locate] 定位结果=" + std::to_wstring(g_ctx->frame && *g_ctx->frame ? 1 : 0) + L" 最宽W=" + std::to_wstring(bestW) + L" trayDip=" + std::to_wstring(g_ctx->trayDip));
}

struct LocateParam { int dummy; };
static void __stdcall DoLocateThunk(void*) { DoLocateFrame(); }

static DWORD WINAPI KnobWorkerMain(LPVOID param) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_diag.attach(static_cast<IXamlDiagnostics*>(param)); // 接管调用者转移的引用
    AppendLog(L"[Worker] 启动旋钮主控线程");

    // 收集视觉树句柄
    auto watcher = winrt::make_self<Watcher>();
    com_ptr<IVisualTreeService3> svc3;
    HRESULT hrSvc = g_diag->QueryInterface(IID_PPV_ARGS(svc3.put()));
    AppendLog(L"[Worker] QI IVisualTreeService3 hr=" + FormatHex(hrSvc));
    if (SUCCEEDED(hrSvc)) {
        HRESULT hrad = svc3->AdviseVisualTreeChange(watcher.get());
        AppendLog(L"[Worker] Advise hr=" + FormatHex(hrad));
        for (int i = 0; i < 30; ++i) {
            if (!g_trayHandles.empty()) break;
            Sleep(200);
        }
        Sleep(300);
        svc3->UnadviseVisualTreeChange(watcher.get());
        AppendLog(L"[Worker] Unadvise 完成，收集到 tray 句柄=" + std::to_wstring(g_trayHandles.size()));
    }

    g_hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (g_hTaskbar) RunFromWindowThread(g_hTaskbar, DoLocateThunk, nullptr, 10000);

    // 首次自动保存基线 + 做一次初始 MEASURE
    CmdParam initCp{1, 6, 0, 0, 0, 0, 0, L"", L"", L""};
    if (g_hTaskbar) RunFromWindowThread(g_hTaskbar, OnUiCommand, &initCp, 20000);
    WriteDone(1);

    long long lastSeq = 1;
    while (true) {
        Sleep(250);
        std::wstring content = ReadWholeFile(CMD_PATH);
        if (content.empty()) continue;
        auto tokens = SplitWs(content);
        if (tokens.size() < 2) continue;
        long long seq = 0;
        try { seq = std::stoll(tokens[0]); } catch (...) { continue; }
        if (seq <= lastSeq) continue;
        lastSeq = seq;

        // 刷新任务栏句柄（万一任务栏重建）
        g_hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (!g_hTaskbar) { WriteDone(seq); continue; }

        int op = 6;
        try { op = std::stoi(tokens[1]); } catch (...) { op = 6; }
        auto* cp = new CmdParam();
        cp->seq = seq; cp->op = op;
        cp->kind = tokens.size() > 2 ? _wtoi(tokens[2].c_str()) : 0;
        cp->a = tokens.size() > 3 ? _wtof(tokens[3].c_str()) : 0;
        cp->b = tokens.size() > 4 ? _wtof(tokens[4].c_str()) : 0;
        cp->c = tokens.size() > 5 ? _wtof(tokens[5].c_str()) : 0;
        cp->d = tokens.size() > 6 ? _wtof(tokens[6].c_str()) : 0;
        cp->s1 = tokens.size() > 3 ? tokens[3] : L"";
        cp->s2 = tokens.size() > 4 ? tokens[4] : L"";
        cp->s3 = tokens.size() > 5 ? tokens[5] : L"";
        if (op == 40) {
            cp->kind = tokens.size() > 2 ? _wtoi(tokens[2].c_str()) : 1;
            cp->s1 = tokens.size() > 3 ? tokens[3] : L"";
            cp->s2 = tokens.size() > 4 ? tokens[4] : L"";
            cp->s3 = tokens.size() > 5 ? tokens[5] : L"";
        } else if (op == 41) {
            cp->s1 = tokens.size() > 2 ? tokens[2] : L"";
            cp->s2 = tokens.size() > 3 ? tokens[3] : L"";
            cp->s3 = tokens.size() > 4 ? tokens[4] : L"";
        }

        AppendLog(L"---- 收到命令 seq=" + std::to_wstring(seq) + L" content=" + content);
        bool ok = RunFromWindowThread(g_hTaskbar, OnUiCommand, cp, 15000);
        AppendLog(L"命令执行 ok=" + std::to_wstring(ok ? 1 : 0) + L" seq=" + std::to_wstring(seq));
        WriteDone(seq);
        delete cp;
    }
    return 0;
}

class TapObject : public winrt::implements<TapObject, IObjectWithSite, winrt::non_agile> {
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override try {
        AppendLog(L"[SetSite] 被调用 PID=" + std::to_wstring(GetCurrentProcessId()));
        if (!pUnkSite) return S_OK;
        com_ptr<IXamlDiagnostics> diag;
        HRESULT hr = pUnkSite->QueryInterface(__uuidof(IXamlDiagnostics), diag.put_void());
        if (FAILED(hr) || !diag) return S_OK;
        // 为 worker 线程额外持有一份引用（detach 移交）
        IXamlDiagnostics* rawForWorker = diag.get();
        rawForWorker->AddRef();
        HANDLE hThread = CreateThread(nullptr, 0, KnobWorkerMain, rawForWorker, 0, nullptr);
        if (hThread) CloseHandle(hThread);
        return S_OK;
    } catch (...) { return E_FAIL; }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID, void** ppvSite) noexcept override {
        if (!ppvSite) return E_POINTER;
        *ppvSite = nullptr;
        return E_NOTIMPL;
    }
};

template <typename T>
struct SimpleFactory : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override try {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppvObject) return E_POINTER;
        *ppvObject = nullptr;
        auto obj = winrt::make_self<T>(); return obj.as(riid, ppvObject);
    } catch (...) { return E_FAIL; }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try {
    if (rclsid == CLSID_TMKnobTap) {
        *ppv = nullptr;
        auto fac = winrt::make_self<SimpleFactory<TapObject>>(); return fac.as(riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
} catch (...) { return E_FAIL; }

STDAPI DllCanUnloadNow() { return S_FALSE; }

using PFN_IXDE = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

static HRESULT SafeCallIxdeInProc(PFN_IXDE fn, const wchar_t* loc) {
    HRESULT hr = E_FAIL;
    __try {
        hr = fn(L"VisualDiagConnection1", GetCurrentProcessId(), L"", loc, CLSID_TMKnobTap, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hr = static_cast<HRESULT>(0xE0000002);
    }
    return hr;
}

static DWORD WINAPI InitThreadProc(LPVOID) {
    Sleep(500);
    AppendLog(L"[InitThread] 旋钮探针启动 PID=" + std::to_wstring(GetCurrentProcessId()));
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    winrt::com_ptr<IClassFactory> factory = winrt::make_self<SimpleFactory<TapObject>>();
    DWORD cookie = 0;
    HRESULT hrReg = CoRegisterClassObject(CLSID_TMKnobTap, factory.get(), CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &cookie);
    AppendLog(L"[InitThread] CoRegisterClassObject hr=" + FormatHex(hrReg));
    HMODULE wux = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux) return 1;
    auto ixde = reinterpret_cast<PFN_IXDE>(GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) return 1;
    wchar_t location[MAX_PATH]{};
    GetModuleFileNameW(g_moduleHandle, location, MAX_PATH);
    HRESULT hrIxde = SafeCallIxdeInProc(ixde, location);
    AppendLog(L"[InitThread] ixde 返回 hr=" + FormatHex(hrIxde));
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_moduleHandle = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, InitThreadProc, nullptr, 0, nullptr);
        if (hThread) CloseHandle(hThread);
    }
    return TRUE;
}
