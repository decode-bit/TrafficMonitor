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
#include <string>
#include <vector>
#include <map>

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;

static const CLSID CLSID_TMProbeTap =
    {0x7f3a9b21, 0x4c6d, 0x4e8f, {0x9a, 0x1b, 0x2c, 0x3d, 0x4e, 0x5f, 0x60, 0x71}};

static std::wstring g_logPath = L"C:\\Users\\Public\\Documents\\tm_probe_result.txt";
static SRWLOCK g_logLock = SRWLOCK_INIT;
static HMODULE g_moduleHandle = nullptr;

static void AppendLog(const std::wstring& text) {
    AcquireSRWLockExclusive(&g_logLock);
    HANDLE h = CreateFileW(L"C:\\Users\\Public\\Documents\\tm_probe_result_v7.txt", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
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

// ---------- 安全的 UI 线程封送（token 注册表，杜绝超时后访问已释放栈内存） ----------
struct CallbackItem {
    void(__stdcall* proc)(void*);
    void* param;
};
static SRWLOCK g_cbLock = SRWLOCK_INIT;
static std::map<ULONG_PTR, CallbackItem> g_callbacks;
static ULONG_PTR g_nextToken = 1;

static LRESULT CALLBACK WindowHookProc(int code, WPARAM wParam, LPARAM lParam) {
    static const UINT msg = RegisterWindowMessageW(L"TMProbe_Recon_Dispatch_Message_V1");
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
        __try { proc(param); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return true;
    }
    static const UINT msg = RegisterWindowMessageW(L"TMProbe_Recon_Dispatch_Message_V1");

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

    // 先 unhook 再清理 map，顺序安全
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

static void DumpTree(const FrameworkElement& el, const FrameworkElement& refEl, int depth, int maxDepth, int& budget, double scale, RECT trayRect, std::wstring& out) {
    if (budget <= 0 || !el) return;
    --budget;
    std::wstring indent(static_cast<size_t>(depth) * 2, L' ');
    std::wstring cls = SafeClassName(el);
    std::wstring name = SafeName(el);

    std::wstring info = indent + L"- [" + cls + L"] name=\"" + name + L"\"";
    try {
        int col = Controls::Grid::GetColumn(el);
        int colspan = Controls::Grid::GetColumnSpan(el);
        info += L" Col=" + std::to_wstring(col);
        if (colspan != 1) info += L" Span=" + std::to_wstring(colspan);
    } catch (...) {}

    try {
        info += L" W=" + std::to_wstring(static_cast<int>(el.ActualWidth() * 10) / 10.0);
        info += L" H=" + std::to_wstring(static_cast<int>(el.ActualHeight() * 10) / 10.0);
        double w = el.Width();
        if (w >= 0) info += L" setW=" + std::to_wstring(static_cast<int>(w * 10) / 10.0);
        if (el.Visibility() != Visibility::Visible) info += L" Collapsed";
        auto m = el.Margin();
        info += L" M=(" + std::to_wstring(static_cast<int>(m.Left)) + L"," + std::to_wstring(static_cast<int>(m.Top)) + L"," + std::to_wstring(static_cast<int>(m.Right)) + L"," + std::to_wstring(static_cast<int>(m.Bottom)) + L")";
        auto ha = el.HorizontalAlignment();
        if (ha != HorizontalAlignment::Stretch) info += L" HAlign=" + std::to_wstring(static_cast<int>(ha));
    } catch (...) {}

    if (refEl) {
        try {
            auto tr = el.TransformToVisual(refEl);
            auto p0 = tr.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
            int sx = static_cast<int>(trayRect.left + p0.X * scale);
            int sy = static_cast<int>(trayRect.top + p0.Y * scale);
            info += L" | DIP=(" + std::to_wstring(static_cast<int>(p0.X * 10) / 10.0) + L"," + std::to_wstring(static_cast<int>(p0.Y * 10) / 10.0) + L") 屏X=" + std::to_wstring(sx) + L" Y=" + std::to_wstring(sy);
        } catch (...) {}
    }
    out += info + L"\n";

    if (depth >= maxDepth) return;

    try {
        if (auto grid = el.try_as<Controls::Grid>()) {
            auto cols = grid.ColumnDefinitions();
            uint32_t cc = cols.Size();
            std::wstring colInfo = indent + L"    [列定义 " + std::to_wstring(cc) + L"列]: ";
            for (uint32_t c = 0; c < cc && c < 20; ++c) {
                try {
                    auto cd = cols.GetAt(c);
                    auto gl = cd.Width();
                    double aw = -1;
                    try { aw = cd.ActualWidth(); } catch (...) {}
                    wchar_t buf[160]{};
                    swprintf_s(buf, L"C%u(W=%.1f T=%d Act=%.1f) ", c, gl.Value, static_cast<int>(gl.GridUnitType), aw);
                    colInfo += buf;
                } catch (...) {}
            }
            out += colInfo + L"\n";
        }
    } catch (...) {}

    try {
        int childCount = Media::VisualTreeHelper::GetChildrenCount(el);
        for (int i = 0; i < childCount && budget > 0; ++i) {
            try {
                auto child = Media::VisualTreeHelper::GetChild(el, i).try_as<FrameworkElement>();
                if (child) {
                    DumpTree(child, refEl, depth + 1, maxDepth, budget, scale, trayRect, out);
                }
            } catch (...) {}
        }
    } catch (...) {}
}

struct TaskbarSearchResult {
    std::mutex lock;
    std::vector<InstanceHandle> taskbarFrameHandles;
    std::vector<InstanceHandle> trayFrameHandles;
    std::vector<InstanceHandle> rootGridHandles;
    std::vector<std::wstring> rootTypeNames;
    std::map<std::wstring, int> taskbarLikeTypeNames;
    int totalCallbacks = 0;
    HANDLE evtFound = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~TaskbarSearchResult() { if (evtFound) CloseHandle(evtFound); }
};

struct Watcher : winrt::implements<Watcher, IVisualTreeServiceCallback2, winrt::non_agile> {
    std::shared_ptr<TaskbarSearchResult> data;
    Watcher(std::shared_ptr<TaskbarSearchResult> d) : data(d) {}

    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element, VisualMutationType mutationType) noexcept override {
        try {
            if (!data) return S_OK;
            std::lock_guard<std::mutex> lk(data->lock);
            data->totalCallbacks++;
            if (mutationType == Add) {
                std::wstring typeStr = element.Type ? element.Type : L"";
                std::wstring nameStr = element.Name ? element.Name : L"";
                if (relation.Parent == 0) {
                    data->rootTypeNames.push_back(typeStr + L"(N=" + nameStr + L")");
                }
                if (typeStr.find(L"Taskbar") != std::wstring::npos || typeStr.find(L"Tray") != std::wstring::npos || nameStr.find(L"RootGrid") != std::wstring::npos) {
                    data->taskbarLikeTypeNames[typeStr] += 1;
                }
                if (typeStr == L"SystemTray.SystemTrayFrame" && data->trayFrameHandles.size() < 4) {
                    data->trayFrameHandles.push_back(element.Handle);
                }
                if (typeStr == L"Taskbar.TaskbarFrame" && data->taskbarFrameHandles.size() < 4) {
                    data->taskbarFrameHandles.push_back(element.Handle);
                    SetEvent(data->evtFound);
                }
                if (nameStr == L"RootGrid" && data->rootGridHandles.size() < 8) {
                    data->rootGridHandles.push_back(element.Handle);
                }
            }
        } catch (...) {}
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override {
        return S_OK;
    }
};

struct WalkParam {
    com_ptr<IXamlDiagnostics> diag;
    std::shared_ptr<TaskbarSearchResult> data;
};

static void DumpHandle(InstanceHandle hHandle, const WalkParam* wp, const std::wstring& label) {
    try {
        if (!hHandle) return;
        ::IInspectable* rawIns = nullptr;
        HRESULT hr = wp->diag->GetIInspectableFromHandle(hHandle, &rawIns);
        if (FAILED(hr) || !rawIns) {
            AppendLog(label + L" GetIInspectableFromHandle 失败 hr=" + FormatHex(hr));
            return;
        }
        winrt::com_ptr<::IInspectable> ins;
        ins.attach(rawIns); // attach 直接接管原有引用，不再多 AddRef

        void* abiEl = nullptr;
        HRESULT qhr = ins.get()->QueryInterface(winrt::guid_of<FrameworkElement>(), &abiEl);
        if (FAILED(qhr) || !abiEl) {
            AppendLog(label + L" QI(FrameworkElement) 失败 hr=" + FormatHex(qhr));
            return;
        }
        FrameworkElement el{abiEl, take_ownership_from_abi};

        FrameworkElement refEl = el;
        RECT trayRect{0, 0, 0, 0};
        HWND hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (hTaskbar) GetWindowRect(hTaskbar, &trayRect);
        UINT dpi = hTaskbar ? GetDpiForWindow(hTaskbar) : 96;
        double scale = dpi / 96.0;
        std::wstring tree;
        try {
            int budget = 500;
            AppendLog(L"===== " + label + L" 类=" + SafeClassName(el) + L" Name=" + SafeName(el) + L" 任务栏屏原点=(" + std::to_wstring(trayRect.left) + L"," + std::to_wstring(trayRect.top) + L") scale=" + std::to_wstring(scale) + L" =====");
            DumpTree(el, refEl, 0, 4, budget, scale, trayRect, tree);
            AppendLog(tree);
        } catch (...) {
            AppendLog(L"转储子树时发生异常");
        }
    } catch (...) {
        AppendLog(L"DumpHandle 外部异常");
    }
}

static void DescribeOne(const std::wstring& prefix, const FrameworkElement& el, const FrameworkElement& refEl, double scale, RECT trayRect, std::wstring& out) {
    std::wstring cls = SafeClassName(el);
    std::wstring name = SafeName(el);
    std::wstring s = prefix + L"[" + cls + L"] name=\"" + name + L"\"";
    try {
        s += L" W=" + std::to_wstring(static_cast<int>(el.ActualWidth() * 10) / 10.0) + L" H=" + std::to_wstring(static_cast<int>(el.ActualHeight() * 10) / 10.0);
        auto m = el.Margin();
        s += L" M=(" + std::to_wstring(static_cast<int>(m.Left)) + L"," + std::to_wstring(static_cast<int>(m.Top)) + L"," + std::to_wstring(static_cast<int>(m.Right)) + L"," + std::to_wstring(static_cast<int>(m.Bottom)) + L")";
        s += L" HAlign=" + std::to_wstring(static_cast<int>(el.HorizontalAlignment()));
        double mw = el.MaxWidth();
        if (mw < 1e20) s += L" MaxW=" + std::to_wstring(static_cast<int>(mw));
        if (el.Visibility() != Visibility::Visible) s += L" Collapsed";
    } catch (...) {}
    if (refEl) {
        try {
            auto tr = el.TransformToVisual(refEl);
            auto p0 = tr.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
            s += L" DIPx=" + std::to_wstring(static_cast<int>(p0.X * 10) / 10.0) + L" DIPy=" + std::to_wstring(static_cast<int>(p0.Y * 10) / 10.0) + L" 屏X=" + std::to_wstring((int)(trayRect.left + p0.X * scale));
        } catch (...) {}
    }
    out += s + L"\n";
    if (auto grid = el.try_as<Controls::Grid>()) {
        try {
            auto cols = grid.ColumnDefinitions();
            if (cols.Size() > 0) {
                std::wstring cs = L"    列: ";
                for (uint32_t c = 0; c < cols.Size() && c < 20; ++c) {
                    auto cd = cols.GetAt(c);
                    auto gl = cd.Width();
                    wchar_t b[80]{};
                    swprintf_s(b, L"C%u(W=%.1f T=%d Act=%.1f) ", c, gl.Value, (int)gl.GridUnitType, (double)cd.ActualWidth());
                    cs += b;
                }
                out += cs + L"\n";
            }
        } catch (...) {}
    }
}

static void DumpContainerWide(const FrameworkElement& el, const FrameworkElement& refEl, int depth, int maxDepth, int& budget, double scale, RECT trayRect, std::wstring& out) {
    if (budget <= 0 || !el) return;
    --budget;
    std::wstring ind(static_cast<size_t>(depth) * 2, L' ');
    DescribeOne(ind, el, refEl, scale, trayRect, out);
    try {
        int n = Media::VisualTreeHelper::GetChildrenCount(el);
        int childDumped = 0;
        for (int i = 0; i < n && budget > 0; ++i) {
            auto ch = Media::VisualTreeHelper::GetChild(el, i).try_as<FrameworkElement>();
            if (!ch) continue;
            // 对按钮只打印前2个和最后2个，避免刷屏；对容器/托盘全打印
            std::wstring cn = SafeClassName(ch);
            int total = n;
            if (cn == L"Taskbar.TaskListButton") {
                childDumped++;
                if (total > 5 && childDumped > 2 && childDumped < total - 1) continue;
            }
            DumpContainerWide(ch, refEl, depth + 1, maxDepth, budget, scale, trayRect, out);
        }
    } catch (...) {}
}

static void DumpUpChain(FrameworkElement start, const FrameworkElement& refEl, double scale, RECT trayRect, const std::wstring& title) {
    std::wstring out = L"===== 父链: " + title + L" =====\n";
    DescribeOne(L"  起点 ", start, refEl, scale, trayRect, out);
    DependencyObject cur = start.Parent();
    for (int lv = 1; lv <= 8 && cur; ++lv) {
        auto fe = cur.try_as<FrameworkElement>();
        if (!fe) { out += L"  (非FrameworkElement父级，停止)\n"; break; }
        std::wstring lvTag = L"  父" + std::to_wstring(lv) + L" ";
        DescribeOne(lvTag, fe, refEl, scale, trayRect, out);
        // 打印该父级的所有直接子元素
        try {
            int n = Media::VisualTreeHelper::GetChildrenCount(fe);
            out += L"      子元素共 " + std::to_wstring(n) + L" 个:\n";
            for (int i = 0; i < n && i < 20; ++i) {
                auto ch = Media::VisualTreeHelper::GetChild(fe, i).try_as<FrameworkElement>();
                if (ch) DescribeOne(L"        子" + std::to_wstring(i) + L": ", ch, refEl, scale, trayRect, out);
            }
        } catch (...) {}
        cur = fe.Parent();
    }
    AppendLog(out);
}

std::shared_ptr<FrameworkElement> g_expFrame = nullptr;
struct ExperimentState {
    std::shared_ptr<FrameworkElement> targetFrame;
    Thickness oldMargin{};
    bool applied = false;
};

static void LogButtonsRange(const std::wstring& tag, const FrameworkElement& frame, const FrameworkElement& refEl, double scale, RECT trayRect) {
    try {
        std::wstring s = L"[" + tag + L"] TaskbarFrame ActualW=" + std::to_wstring(frame.ActualWidth()) + L" Margin.R=" + std::to_wstring(frame.Margin().Right);
        auto repeater = Media::VisualTreeHelper::GetChild(Media::VisualTreeHelper::GetChild(frame, 0).try_as<FrameworkElement>(), 1); // RootGrid->child1 = TaskbarFrameRepeater
        FrameworkElement repEl = nullptr;
        int nc0 = Media::VisualTreeHelper::GetChildrenCount(frame);
        for (int i = 0; i < nc0; ++i) {
            auto ch = Media::VisualTreeHelper::GetChild(frame, i).try_as<FrameworkElement>();
            if (ch && SafeName(ch) == L"RootGrid") {
                int nr = Media::VisualTreeHelper::GetChildrenCount(ch);
                for (int j = 0; j < nr; ++j) {
                    auto rc = Media::VisualTreeHelper::GetChild(ch, j).try_as<FrameworkElement>();
                    if (rc && SafeName(rc) == L"TaskbarFrameRepeater") { repEl = rc; break; }
                }
            }
        }
        if (repEl) {
            s += L" | Repeater ActualW=" + std::to_wstring(repEl.ActualWidth());
            int nb = Media::VisualTreeHelper::GetChildrenCount(repEl);
            int maxR = 0, minL = 999999;
            s += L" | 按钮数=" + std::to_wstring(nb) + L" 各按钮(左~右):";
            for (int i = 0; i < nb; ++i) {
                auto b = Media::VisualTreeHelper::GetChild(repEl, i).try_as<FrameworkElement>();
                if (!b) continue;
                try {
                    auto tr = b.TransformToVisual(refEl);
                    auto p0 = tr.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
                    int bl = (int)(trayRect.left + p0.X * scale);
                    int br = (int)(bl + b.ActualWidth() * scale);
                    if (bl < minL) minL = bl;
                    if (br > maxR) maxR = br;
                    s += L" " + std::to_wstring(bl) + L"~" + std::to_wstring(br);
                } catch (...) {}
            }
            s += L" | 按钮最左=" + std::to_wstring(minL) + L" 按钮最右=" + std::to_wstring(maxR);
        }
        AppendLog(s);
    } catch (...) {
        AppendLog(L"LogButtonsRange 异常");
    }
}

static void __stdcall ApplyReserveStep1(void* p) {
    auto* st = static_cast<ExperimentState*>(p);
    HWND hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT trayRect{0, 0, 0, 0}; if (hTaskbar) GetWindowRect(hTaskbar, &trayRect);
    double scale = hTaskbar ? (GetDpiForWindow(hTaskbar) / 96.0) : 2.0;

    LogButtonsRange(L"修改前", *st->targetFrame, *st->targetFrame, scale, trayRect);
    Thickness om = (*st->targetFrame).Margin();
    st->oldMargin = om;
    // 托盘宽 DIP（443.5）+ 预留 211.5 DIP（423px / 2）= 655.0 DIP
    double reserveDip = 423.0 / scale;
    double trayDip = (2953.0 - trayRect.left) / scale; // 系统托盘左边缘相对任务栏左边的 DIP
    double rightMargin = trayDip + reserveDip;
    Thickness nm{om.Left, om.Top, (float)rightMargin, om.Bottom};
    (*st->targetFrame).Margin(nm);
    st->applied = true;
    AppendLog(L"[v7] 已设置 Margin.Right = " + std::to_wstring(rightMargin) + L" DIP (托盘右缘占位 + 423px 预留)");
}

static void __stdcall CheckReserveStep2(void* p) {
    auto* st = static_cast<ExperimentState*>(p);
    HWND hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT trayRect{0, 0, 0, 0}; if (hTaskbar) GetWindowRect(hTaskbar, &trayRect);
    double scale = hTaskbar ? (GetDpiForWindow(hTaskbar) / 96.0) : 2.0;
    LogButtonsRange(L"修改后2.5s", *st->targetFrame, *st->targetFrame, scale, trayRect);
}

static void __stdcall RestoreReserveStep3(void* p) {
    auto* st = static_cast<ExperimentState*>(p);
    if (st->applied) {
        (*st->targetFrame).Margin(st->oldMargin);
        st->applied = false;
        AppendLog(L"[v7] 已自动恢复原始 Margin.Right = " + std::to_wstring(st->oldMargin.Right));
    }
}

static void __stdcall DoWalk(void* p) {
    WalkParam* wp = static_cast<WalkParam*>(p);
    std::vector<InstanceHandle> trays;
    {
        std::lock_guard<std::mutex> lk(wp->data->lock);
        trays = wp->data->trayFrameHandles;
    }
    // 找主任务栏的 SystemTray（父Grid宽度接近任务栏全宽的）
    FrameworkElement mainTray = nullptr;
    for (size_t i = 0; i < trays.size(); ++i) {
        try {
            ::IInspectable* raw = nullptr;
            if (FAILED(wp->diag->GetIInspectableFromHandle(trays[i], &raw)) || !raw) continue;
            winrt::com_ptr<::IInspectable> ins; ins.attach(raw);
            void* abi = nullptr;
            if (FAILED(ins.get()->QueryInterface(winrt::guid_of<FrameworkElement>(), &abi)) || !abi) continue;
            FrameworkElement tray{abi, take_ownership_from_abi};
            auto pGridObj = tray.Parent();
            auto pGrid = pGridObj ? pGridObj.try_as<Controls::Grid>() : Controls::Grid{nullptr};
            if (!pGrid) continue;
            AppendLog(L"[v7] Tray #" + std::to_wstring(i) + L" W=" + std::to_wstring(tray.ActualWidth()) + L" ParentGridW=" + std::to_wstring(pGrid.ActualWidth()));
            if (pGrid.ActualWidth() > 1800) { // 1920 DIP 主任务栏（区别于1080副容器）
                // 找它的兄弟 Taskbar.TaskbarFrame（父Grid的子0）
                int nc = Media::VisualTreeHelper::GetChildrenCount(pGrid);
                for (int c = 0; c < nc; ++c) {
                    auto ch = Media::VisualTreeHelper::GetChild(pGrid, c).try_as<FrameworkElement>();
                    if (ch && SafeClassName(ch) == L"Taskbar.TaskbarFrame") {
                        HWND hTb = FindWindowW(L"Shell_TrayWnd", nullptr);
                        RECT r{}; if (hTb) GetWindowRect(hTb, &r);
                        double sc = hTb ? GetDpiForWindow(hTb)/96.0 : 2.0;
                        auto tr = ch.TransformToVisual(pGrid);
                        auto p0 = tr.TransformPoint(winrt::Windows::Foundation::Point{0,0});
                        if (pGrid.ActualWidth() * sc > 3500 && p0.Y >= 0) {
                            // 确保这个 Frame 在屏幕可见任务栏上（W=1920且高度48）
                            if (ch.ActualWidth() > 1800 && ch.ActualHeight() > 40) {
                                mainTray = tray;
                                // 把 Frame 指针存进全局供实验用
                                // 这里存一份独立副本
                                extern std::shared_ptr<FrameworkElement> g_expFrame;
                                g_expFrame = std::make_shared<FrameworkElement>(ch);
                                break;
                            }
                        }
                    }
                }
            }
            if (mainTray) break;
        } catch (...) {}
    }
    extern std::shared_ptr<FrameworkElement> g_expFrame;
    if (!g_expFrame) { AppendLog(L"[v7] 未找到主任务栏 Frame"); return; }

    auto* st = new ExperimentState();
    st->targetFrame = g_expFrame;
    HWND hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    RunFromWindowThread(hTaskbar, ApplyReserveStep1, st, 10000);
    Sleep(2500);
    RunFromWindowThread(hTaskbar, CheckReserveStep2, st, 10000);
    AppendLog(L"[v7] 进入25秒保持期，外部可测量与截图...");
    Sleep(25000);
    RunFromWindowThread(hTaskbar, CheckReserveStep2, st, 10000);
    RunFromWindowThread(hTaskbar, RestoreReserveStep3, st, 10000);
    Sleep(500);
    RunFromWindowThread(hTaskbar, RestoreReserveStep3, st, 10000);
    AppendLog(L"V7_EXPERIMENT_ALL_DONE");
}
struct ProbeContext {
    com_ptr<IXamlDiagnostics> diag;
    winrt::com_ptr<Watcher> watcher;
    std::shared_ptr<TaskbarSearchResult> data;
};

struct AdviseParam {
    com_ptr<IXamlDiagnostics> diag;
    IVisualTreeServiceCallback* cb;
    HRESULT hr;
    HANDLE done;
};

static DWORD WINAPI AdviseThreadProc(LPVOID p) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    auto* ap = static_cast<AdviseParam*>(p);
    try {
        auto service = ap->diag.as<IVisualTreeService3>();
        ap->hr = service->AdviseVisualTreeChange(ap->cb);
    } catch (...) { ap->hr = E_FAIL; }
    SetEvent(ap->done);
    return 0;
}

static DWORD WINAPI UnadviseThreadProc(LPVOID p) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    auto* ap = static_cast<AdviseParam*>(p);
    try {
        auto service = ap->diag.as<IVisualTreeService3>();
        service->UnadviseVisualTreeChange(ap->cb);
    } catch (...) {}
    return 0;
}

static DWORD WINAPI ContextWorkerThread(LPVOID param) {
    std::unique_ptr<ProbeContext> ctx(static_cast<ProbeContext*>(param));

    AdviseParam* ap = new AdviseParam{ctx->diag, ctx->watcher.get(), E_FAIL, CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    HANDLE hAdviseThread = CreateThread(nullptr, 0, AdviseThreadProc, ap, 0, nullptr);
    bool adviseDone = false;
    if (hAdviseThread) {
        adviseDone = (WaitForSingleObject(ap->done, 15000) == WAIT_OBJECT_0);
        CloseHandle(hAdviseThread);
    }
    CloseHandle(ap->done);
    if (adviseDone) {
        AppendLog(L"[Context] AdviseVisualTreeChange 返回 hr=" + FormatHex(ap->hr));
        delete ap;
    } else {
        AppendLog(L"[Context] AdviseVisualTreeChange 等待超时");
    }

    WaitForSingleObject(ctx->data->evtFound, 10000);
    Sleep(600);

    AdviseParam* uap = new AdviseParam{ctx->diag, ctx->watcher.get(), E_FAIL, nullptr};
    HANDLE hUnThread = CreateThread(nullptr, 0, UnadviseThreadProc, uap, 0, nullptr);
    if (hUnThread) {
        DWORD wr = WaitForSingleObject(hUnThread, 5000);
        CloseHandle(hUnThread);
        if (wr == WAIT_OBJECT_0) delete uap; // 超时则有意不释放，防止后台线程访问已释放内存
    }

    HWND hTaskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    std::wstring rootsSummary;
    std::wstring likeSummary;
    int totalCb = 0;
    {
        std::lock_guard<std::mutex> lk(ctx->data->lock);
        totalCb = ctx->data->totalCallbacks;
        for (auto& s : ctx->data->rootTypeNames) rootsSummary += s + L"; ";
        int cnt = 0;
        for (auto& kv : ctx->data->taskbarLikeTypeNames) {
            likeSummary += kv.first + L"(x" + std::to_wstring(kv.second) + L"), ";
            if (++cnt > 25) { likeSummary += L"... "; break; }
        }
    }
    AppendLog(L"[Context统计] 总回调=" + std::to_wstring(totalCb) + L" 根节点=[" + rootsSummary + L"] 相关类型=[" + likeSummary + L"]");

    if (hTaskbar) {
        WalkParam* wp = new WalkParam{ctx->diag, ctx->data};
        bool ok = RunFromWindowThread(hTaskbar, DoWalk, wp, 20000);
        AppendLog(L"[Context] RunFromWindowThread 结果 ok=" + std::to_wstring(ok));
    } else {
        AppendLog(L"[Context] 找不到 Shell_TrayWnd!");
    }
    AppendLog(L"CONTEXT_PROBE_FINISHED");
    return 0;
}

class TapObject : public winrt::implements<TapObject, IObjectWithSite, winrt::non_agile> {
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override try {
        AppendLog(L"[SetSite] 被调用，当前进程PID=" + std::to_wstring(GetCurrentProcessId()));
        if (!pUnkSite) return S_OK;

        com_ptr<IXamlDiagnostics> diag;
        HRESULT hr = pUnkSite->QueryInterface(__uuidof(IXamlDiagnostics), diag.put_void());
        if (FAILED(hr) || !diag) {
            AppendLog(L"[SetSite] QI(IXamlDiagnostics) 失败 hr=" + FormatHex(hr));
            return S_OK;
        }

        BSTR bstrInit = nullptr;
        HRESULT hrInit = diag->GetInitializationData(&bstrInit);
        AppendLog(L"[SetSite] GetInitializationData hr=" + FormatHex(hrInit) + L" 内容=[" + (bstrInit ? std::wstring(bstrInit) : L"<null>") + L"]");
        if (bstrInit) SysFreeString(bstrInit);

        auto* heapCtx = new ProbeContext();
        heapCtx->diag = diag;
        heapCtx->data = std::make_shared<TaskbarSearchResult>();
        heapCtx->watcher = winrt::make_self<Watcher>(heapCtx->data);

        HANDLE hThread = CreateThread(nullptr, 0, ContextWorkerThread, heapCtx, 0, nullptr);
        if (hThread) {
            CloseHandle(hThread);
            AppendLog(L"[SetSite] 已启动独立侦察线程");
        } else {
            AppendLog(L"[SetSite] 创建线程失败");
            delete heapCtx;
        }
        return S_OK;
    } catch (...) {
        return E_FAIL;
    }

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
    } catch (...) {
        return E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override {
        return S_OK;
    }
};

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try {
    if (rclsid == CLSID_TMProbeTap) {
        *ppv = nullptr;
        auto fac = winrt::make_self<SimpleFactory<TapObject>>(); return fac.as(riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
} catch (...) {
    return E_FAIL;
}

STDAPI DllCanUnloadNow() {
    return S_FALSE;
}

static std::wstring FixedLogPath() {
    return L"C:\\Users\\Public\\Documents\\tm_probe_result_v7.txt";
}
static void WriteLogFixed(const std::wstring& s) {
    AcquireSRWLockExclusive(&g_logLock);
    g_logPath = FixedLogPath();
    ReleaseSRWLockExclusive(&g_logLock);
    AppendLog(s);
}

using PFN_IXDE = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

static HRESULT SafeCallIxdeInProc(PFN_IXDE fn, const wchar_t* loc) {
    HRESULT hr = E_FAIL;
    __try {
        hr = fn(L"VisualDiagConnection1", GetCurrentProcessId(), L"", loc, CLSID_TMProbeTap, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hr = static_cast<HRESULT>(0xE0000002);
    }
    return hr;
}

static DWORD WINAPI InitThreadProc(LPVOID) {
    Sleep(500);
    WriteLogFixed(L"[InitThread] 在 explorer 进程内启动，PID=" + std::to_wstring(GetCurrentProcessId()));

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WriteLogFixed(L"[InitThread] CoInitializeEx hr=" + FormatHex(hrCo));

    // 1. 在当前进程（explorer）内注册 COM 类工厂（内存注册，不依赖注册表）
    winrt::com_ptr<IClassFactory> factory = winrt::make_self<SimpleFactory<TapObject>>();
    DWORD cookie = 0;
    HRESULT hrReg = CoRegisterClassObject(CLSID_TMProbeTap, factory.get(), CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &cookie);
    WriteLogFixed(L"[InitThread] CoRegisterClassObject hr=" + FormatHex(hrReg) + L" cookie=" + std::to_wstring(cookie));

    // 2. 同时在 explorer 内调用 InitializeXamlDiagnosticsEx（第3、6参数传 nullptr）
    HMODULE wux = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux) {
        WriteLogFixed(L"[InitThread] LoadLibrary Windows.UI.Xaml.dll 失败");
        return 1;
    }
    auto ixde = reinterpret_cast<PFN_IXDE>(GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) {
        WriteLogFixed(L"[InitThread] GetProcAddress ixde 失败");
        return 1;
    }
    wchar_t location[MAX_PATH]{};
    GetModuleFileNameW(g_moduleHandle, location, MAX_PATH);
    WriteLogFixed(L"[InitThread] 自身路径=" + std::wstring(location));

    HRESULT hrIxde = SafeCallIxdeInProc(ixde, location);
    WriteLogFixed(L"[InitThread] ixde 返回 hr=" + FormatHex(hrIxde));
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