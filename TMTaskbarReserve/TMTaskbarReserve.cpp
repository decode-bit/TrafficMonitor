// TMTaskbarReserve.cpp
// 随 TrafficMonitor 同目录分发的 Windows 11 任务栏原生槽位预留模块（固定区域预留版）。
//
// 原理（彻底绕开“压 TaskbarFrame 宽度导致右侧磨砂背景被剪掉”的障碍）：
//   外层 Taskbar.TaskbarFrame 和它的 BackgroundControl 完全不碰，任务栏磨砂背景永远 100% 满宽连续。
//   只对按钮列表容器 TaskbarFrameRepeater（内部 ItemsRepeater）做三件事：
//     1) HorizontalAlignment 设为 Center（在“任务栏左边缘 ~ TM 左边缘前 12px”的可用安全区间内居中，
//        按钮少时左右留白均匀不贴左边缘，按钮多时用满整个安全区间）；
//     2) 通过固定的 Margin.Left / Margin.Right 圈定上述安全区间，并设固定 MaxWidth = 安全区间宽度，
//        数学上保证容器右边缘永不越过 TM 左侧安全线（不触碰外层磨砂背景，也不浪费左侧空间）；
//     3) 给应用按钮 Taskbar.TaskListButton 设置恒定 MaxWidth 上限（126 DIP），
//        设好后稳态绝不重复写属性，开关窗口的排版与恢复动画 100% 交给 Windows 原生布局器一次完成。
//   TrafficMonitor 窗口本身继续由官方原版逻辑紧贴系统托盘左侧摆放，完整显示、不精简、不隐藏。
//
// 安全与还原：
//   - 所有 XAML 属性读写均通过 WH_CALLWNDPROC + SendMessageTimeout 封送到任务栏 UI 线程执行；
//   - 关闭任务栏窗口、关闭配置或主程序正常退出：主程序写 enabled=0，模块 300ms 内还原全部属性；
//   - 主程序被强杀/崩溃：进程句柄 signal 或 2 秒心跳超时触发立即还原；
//   - 不修改任何注册表项（TaskbarGlomLevel 等一概不碰）。

#include <Windows.h>
#include <oleauto.h>
#include <UIAutomation.h>
#include <objbase.h>
#include <unknwn.h>
#include <ocidl.h>
#include <winstring.h>
#include <Windows.UI.Xaml.h>
#include <xamlom.h>

#pragma comment(lib, "UIAutomationCore.lib")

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
#include <atomic>
#include <cmath>
#include <limits>

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;

namespace {
    const CLSID CLSID_TMReserveTap =
        {0xb4e29a10, 0x6f3c, 0x4a5d, {0x9e, 0x12, 0x3c, 0x7a, 0x8b, 0x9d, 0x0e, 0x5f}};

    const LONG TM_SHARED_MAGIC = 0x54524D53;
    const LONG TM_SHARED_VERSION = 3;

#pragma pack(push, 4)
    struct TMReserveShared {
        volatile LONG magic;
        volatile LONG version;
        volatile LONG explorerPid;
        volatile LONG dllHeartbeat;
        volatile LONG dllStatus;         // 0=初始化 1=已连接待命 2=预留生效中 3=已还原/停用 4=定位或重试中
        volatile LONG slotLeftScreen;    // 诊断输出：当前按钮群最右边缘屏幕 X
        volatile LONG slotTrayLeft;      // 诊断输出：托盘左边缘屏幕像素
        volatile LONG tmLeftPx;          // 主程序写入：TM 窗口屏幕绝对左边缘 X（像素）
        volatile LONG tmTopPx;           // 主程序写入：TM 窗口屏幕绝对上边缘 Y（像素）

        volatile LONG tmPid;             // 主程序写入：主进程 PID
        volatile LONG enabled;           // 主程序写入：1=请求开启 0=请求关闭
        volatile LONG reserveWidthPx;    // 主程序写入：TM 窗口宽度（像素）
        volatile LONG tmHeartbeat;       // 主程序写入：主程序心跳
        volatile LONG taskbarHwndLo;     // 主程序写入：目标任务栏窗口句柄低 32 位
        volatile LONG taskbarHwndHi;     // 主程序写入：目标任务栏窗口句柄高 32 位
    };
#pragma pack(pop)

    static HMODULE g_hModule = nullptr;

    struct SharedMemClient {
        HANDLE hMap = nullptr;
        TMReserveShared* p = nullptr;

        bool OpenExisting() {
            if (p) return true;
            DWORD sid = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &sid);
            std::wstring name = L"Local\\TMReserveShared_v3_S" + std::to_wstring(sid);
            hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
            if (!hMap) return false;
            p = reinterpret_cast<TMReserveShared*>(MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(TMReserveShared)));
            if (!p) { CloseHandle(hMap); hMap = nullptr; return false; }
            return true;
        }
        ~SharedMemClient() {
            if (p) UnmapViewOfFile(p);
            if (hMap) CloseHandle(hMap);
        }
    };

    // ---------------- 安全的 UI 线程同步投递 ----------------
    struct CallbackItem {
        void(__stdcall* proc)(void*);
        void* param;
    };
    static SRWLOCK g_cbLock = SRWLOCK_INIT;
    static std::vector<std::pair<ULONG_PTR, CallbackItem>> g_callbacks;
    static std::atomic<ULONG_PTR> g_nextToken{1};

    static const UINT GetDispatchMsg() {
        return RegisterWindowMessageW(L"TMTaskbarReserve_Dispatch_Msg_V2");
    }

    static LRESULT CALLBACK WindowHookProc(int code, WPARAM wParam, LPARAM lParam) {
        if (code == HC_ACTION) {
            const CWPSTRUCT* cs = reinterpret_cast<const CWPSTRUCT*>(lParam);
            if (cs && cs->message == GetDispatchMsg()) {
                ULONG_PTR token = static_cast<ULONG_PTR>(cs->lParam);
                CallbackItem item{nullptr, nullptr};
                AcquireSRWLockExclusive(&g_cbLock);
                for (auto it = g_callbacks.begin(); it != g_callbacks.end(); ++it) {
                    if (it->first == token) {
                        item = it->second;
                        g_callbacks.erase(it);
                        break;
                    }
                }
                ReleaseSRWLockExclusive(&g_cbLock);
                if (item.proc) {
                    __try { item.proc(item.param); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            }
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    static bool RunOnUiThread(HWND hwnd, void(__stdcall* proc)(void*), void* param, DWORD timeoutMs = 5000) {
        if (!hwnd || !IsWindow(hwnd)) return false;
        DWORD threadId = GetWindowThreadProcessId(hwnd, nullptr);
        if (!threadId) return false;
        if (threadId == GetCurrentThreadId()) {
            __try { proc(param); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            return true;
        }

        const UINT msg = GetDispatchMsg();
        ULONG_PTR token = g_nextToken.fetch_add(1);

        AcquireSRWLockExclusive(&g_cbLock);
        g_callbacks.push_back({token, {proc, param}});
        ReleaseSRWLockExclusive(&g_cbLock);

        HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, WindowHookProc, g_hModule, threadId);
        if (!hook) {
            AcquireSRWLockExclusive(&g_cbLock);
            for (auto it = g_callbacks.begin(); it != g_callbacks.end(); ++it) {
                if (it->first == token) { g_callbacks.erase(it); break; }
            }
            ReleaseSRWLockExclusive(&g_cbLock);
            return false;
        }

        DWORD_PTR msgResult = 0;
        BOOL sent = SendMessageTimeoutW(hwnd, msg, 0, static_cast<LPARAM>(token), SMTO_ABORTIFHUNG, timeoutMs, &msgResult);
        bool executed = false;
        AcquireSRWLockExclusive(&g_cbLock);
        bool stillInMap = false;
        for (auto it = g_callbacks.begin(); it != g_callbacks.end(); ++it) {
            if (it->first == token) { stillInMap = true; break; }
        }
        if (stillInMap) {
            for (auto it = g_callbacks.begin(); it != g_callbacks.end(); ++it) {
                if (it->first == token) { g_callbacks.erase(it); break; }
            }
        } else {
            executed = true;
        }
        ReleaseSRWLockExclusive(&g_cbLock);

        UnhookWindowsHookEx(hook);
        return sent && executed;
    }

    static std::wstring SafeClassName(const FrameworkElement& el) {
        try { return std::wstring(winrt::get_class_name(el).c_str()); } catch (...) { return L""; }
    }

    static std::wstring SafeName(const FrameworkElement& el) {
        try { return std::wstring(el.Name().c_str()); } catch (...) { return L""; }
    }

    static FrameworkElement FindByName(const FrameworkElement& root, const std::wstring& name, int depth, int maxDepth) {
        if (!root || depth > maxDepth) return nullptr;
        if (SafeName(root) == name) return root;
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

    static void FindRepeaterFallback(const FrameworkElement& root, FrameworkElement& out, int depth) {
        if (!root || depth > 7) return;
        if (SafeClassName(root).find(L"ItemsRepeater") != std::wstring::npos) { out = root; return; }
        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return; }
        for (int i = 0; i < n && i < 40; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch) {
                    FindRepeaterFallback(ch, out, depth + 1);
                    if (out) return;
                }
            } catch (...) {}
        }
    }

    // 只收集应用按钮（类名严格等于 Taskbar.TaskListButton，绝不含开始按钮面板）
    static void CollectAppButtons(const FrameworkElement& root, std::vector<FrameworkElement>& out, int depth, bool onlyVisible) {
        if (!root || depth > 9) return;
        std::wstring cn = SafeClassName(root);
        if (cn == L"Taskbar.TaskListButton") {
            try {
                if (!onlyVisible || (root.Visibility() == Visibility::Visible && root.ActualWidth() > 10.0))
                    out.push_back(root);
            } catch (...) {}
            return;
        }
        if (cn == L"Taskbar.TaskListButtonPanel") return; // 开始按钮容器，不深入也不修改

        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return; }
        for (int i = 0; i < n && i < 50; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch) CollectAppButtons(ch, out, depth + 1, onlyVisible);
            } catch (...) {}
        }
    }

    // ---------------- 视觉树快照收集 ----------------
    struct TreeSnapshot {
        std::mutex lock;
        std::vector<InstanceHandle> trayFrames;
        std::vector<InstanceHandle> taskbarFrames;
    };

    struct Watcher : winrt::implements<Watcher, IVisualTreeServiceCallback2, winrt::non_agile> {
        std::shared_ptr<TreeSnapshot> data;
        explicit Watcher(std::shared_ptr<TreeSnapshot> d) : data(std::move(d)) {}

        HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation, VisualElement element, VisualMutationType mutationType) noexcept override {
            try {
                if (!data || mutationType != Add) return S_OK;
                std::wstring typeStr = element.Type ? element.Type : L"";
                std::lock_guard<std::mutex> lk(data->lock);
                if (typeStr == L"SystemTray.SystemTrayFrame" && data->trayFrames.size() < 32) {
                    data->trayFrames.push_back(element.Handle);
                } else if (typeStr == L"Taskbar.TaskbarFrame" && data->taskbarFrames.size() < 32) {
                    data->taskbarFrames.push_back(element.Handle);
                }
            } catch (...) {}
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override {
            return S_OK;
        }
    };

    struct AdviseParam {
        com_ptr<IXamlDiagnostics> diag;
        IVisualTreeServiceCallback* cb;
        HRESULT hr = E_FAIL;
        HANDLE done = nullptr;
        bool isAdvise = true;
    };

    static DWORD WINAPI AdviseCallThread(LPVOID p) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto* ap = static_cast<AdviseParam*>(p);
        try {
            auto service = ap->diag.as<IVisualTreeService3>();
            if (ap->isAdvise) ap->hr = service->AdviseVisualTreeChange(ap->cb);
            else { service->UnadviseVisualTreeChange(ap->cb); ap->hr = S_OK; }
        } catch (...) { ap->hr = E_FAIL; }
        if (ap->done) SetEvent(ap->done);
        return 0;
    }

    static void RunAdviseCall(com_ptr<IXamlDiagnostics> diag, IVisualTreeServiceCallback* cb, bool isAdvise) {
        AdviseParam* ap = new AdviseParam();
        ap->diag = diag;
        ap->cb = cb;
        ap->isAdvise = isAdvise;
        ap->done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE h = CreateThread(nullptr, 0, AdviseCallThread, ap, 0, nullptr);
        if (h) {
            DWORD wr = WaitForSingleObject(ap->done, 12000);
            CloseHandle(h);
            if (wr == WAIT_OBJECT_0) {
                CloseHandle(ap->done);
                delete ap;
                return;
            }
        }
        if (ap->done) CloseHandle(ap->done);
        ap->done = nullptr;
        ap->diag = nullptr;
    }

    // ---------------- XAML 状态（只在 UI 线程回调内读写） ----------------
    static com_ptr<IXamlDiagnostics> g_diag = nullptr;
    static std::shared_ptr<FrameworkElement> g_frame = nullptr;
    static std::shared_ptr<FrameworkElement> g_rep = nullptr;

    static bool g_applied = false;
static bool g_hasBaseline = false;
static bool g_cleanedBtnCapsOnce = false;
    static Thickness g_savedRepMargin{};
    static double g_savedRepMaxWidth = (std::numeric_limits<double>::infinity)();
    static HorizontalAlignment g_savedRepHA = HorizontalAlignment::Stretch;

    static double g_trayReservePx = 0.0;       // 实测的任务栏右侧系统区预留宽（像素，本机约 938px）
    static double g_btnCapDip = 180.0;         // 应用按钮 MaxWidth 上限（DIP），默认原版上限 180 DIP
    static int g_lastBtnCount = -1;            // 上一次统计到的应用按钮个数，用于检测开关窗口
    static bool g_tryFullCapPending = true;
    static ULONGLONG g_settleUntilTick = 0;    // 修改参数后的布局稳定等待期，避免读到旧帧误判超调
    static std::vector<FrameworkElement> g_touchedBtns; // 本轮改过的按钮，供还原清除本地值

    static std::atomic<bool> g_hasFrameAtomic{false};
    static std::atomic<bool> g_appliedAtomic{false};

    // 当前模块正在服务的任务栏句柄（主屏 Shell_TrayWnd 或副屏 Shell_SecondaryTrayWnd，由 worker 线程每轮更新）
    static HWND g_activeTrayHwnd = nullptr;
    static HWND GetActiveTrayHwnd() {
        if (g_activeTrayHwnd && IsWindow(g_activeTrayHwnd)) return g_activeTrayHwnd;
        return FindWindowW(L"Shell_TrayWnd", nullptr);
    }

    static double GetScaleForTray() {
        HWND hTray = GetActiveTrayHwnd();
        double s = hTray ? (static_cast<double>(GetDpiForWindow(hTray)) / 96.0) : 2.0;
        return s > 0.1 ? s : 2.0;
    }

    static bool ScreenRectPx(const FrameworkElement& el, double scale, double& outX, double& outW) {
        outX = 0; outW = 0;
        try {
            HWND hTray = GetActiveTrayHwnd();
            if (!hTray) return false;
            RECT tr{};
            if (!GetWindowRect(hTray, &tr)) return false;
            double baseX = static_cast<double>(tr.left);
            if (g_frame && *g_frame) {
                auto ftr = (*g_frame).TransformToVisual(nullptr);
                auto fp0 = ftr.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
                baseX = static_cast<double>(tr.left) - fp0.X * scale;
            }
            auto tr1 = el.TransformToVisual(nullptr);
            auto p0 = tr1.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
            outX = baseX + p0.X * scale;
            outW = el.ActualWidth() * scale;
            return true;
        } catch (...) { return false; }
    }

    // 测量按钮容器直接父容器的屏幕左边缘与宽度（像素），用于精确计算左右 Margin 圈定居中安全区
    static bool ParentScreenRectPx(const FrameworkElement& el, double scale, double& outX, double& outW) {
        outX = 0; outW = 0;
        try {
            HWND hTray = GetActiveTrayHwnd();
            if (!hTray) return false;
            RECT tr{};
            if (!GetWindowRect(hTray, &tr)) return false;
            double baseX = static_cast<double>(tr.left);
            if (g_frame && *g_frame) {
                auto ftr = (*g_frame).TransformToVisual(nullptr);
                auto fp0 = ftr.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
                baseX = static_cast<double>(tr.left) - fp0.X * scale;
            }
            auto pObj = Media::VisualTreeHelper::GetParent(el);
            if (!pObj) return false;
            auto pFe = pObj.try_as<FrameworkElement>();
            if (!pFe) return false;
            double pw = pFe.ActualWidth();
            if (pw <= 10.0) return false;
            auto ptr1 = pFe.TransformToVisual(nullptr);
            auto pp0 = ptr1.TransformPoint(winrt::Windows::Foundation::Point{0, 0});
            outX = baseX + pp0.X * scale;
            outW = pw * scale;
            return outW > 200.0;
        } catch (...) { return false; }
    }

    static bool MatchMainFrame(const FrameworkElement& frame, double trayWinWidthPx, double scale) {
        try {
            if (!frame) return false;
            double fw = frame.ActualWidth();
            double fh = frame.ActualHeight();
            if (fw <= 0 || fh < 30) return false;
            if (std::abs(fw * scale - trayWinWidthPx) > 24.0) return false;
            return true;
        } catch (...) { return false; }
    }

    static HWND g_locateTrayHwnd = nullptr;
    static HWND g_baselineTrayHwnd = nullptr;   // 当前 g_trayReservePx 基线是在哪块任务栏测得的

    struct LocateParam {
        com_ptr<IXamlDiagnostics> diag;
        std::shared_ptr<TreeSnapshot> snap;
        double scale = 2.0;
        double trayWinWidthPx = 0.0;
        HWND hTargetTray = nullptr;
        std::wstring probePrefix;
        std::vector<std::shared_ptr<FrameworkElement>> cands;
        std::vector<std::wstring> origNames;
        std::vector<std::wstring> probeNames;
        int matchedIndex = -1;
        bool found = false;
    };

    static bool BindFrameAndRepeater(const FrameworkElement& frame, LocateParam* lp) {
        if (!MatchMainFrame(frame, lp->trayWinWidthPx, lp->scale)) return false;
        g_frame = std::make_shared<FrameworkElement>(frame);
        FrameworkElement rep = FindByName(frame, L"TaskbarFrameRepeater", 0, 6);
        if (!rep) FindRepeaterFallback(frame, rep, 0);
        g_rep = rep ? std::make_shared<FrameworkElement>(rep) : nullptr;
        // 基线常数只在「首次测量」或「切换到另一块目标任务栏」时重测；
        // 同一任务栏上的窗口原地重建（如动背景透明）绝不重测基线，避免在布局未稳定时采到漂移值。
        if (g_baselineTrayHwnd != lp->hTargetTray) {
            g_hasBaseline = false;
            g_cleanedBtnCapsOnce = false;
            g_baselineTrayHwnd = lp->hTargetTray;
        }
        g_applied = false;
        lp->found = true;
        g_hasFrameAtomic.store(true);
        g_appliedAtomic.store(false);
        return true;
    }

    static void __stdcall CollectCandidatesProc(void* p) {
        auto* lp = static_cast<LocateParam*>(p);
        try {
            std::vector<InstanceHandle> tf, tbf;
            {
                std::lock_guard<std::mutex> lk(lp->snap->lock);
                tf = lp->snap->trayFrames;
                tbf = lp->snap->taskbarFrames;
            }
            std::vector<FrameworkElement> rawList;
            auto pushIfFrame = [&](const FrameworkElement& ch) {
                try {
                    if (!ch || SafeClassName(ch) != L"Taskbar.TaskbarFrame") return;
                    if (!MatchMainFrame(ch, lp->trayWinWidthPx, lp->scale)) return;
                    rawList.push_back(ch);
                } catch (...) {}
            };

            for (InstanceHandle h : tf) {
                try {
                    ::IInspectable* raw = nullptr;
                    if (FAILED(lp->diag->GetIInspectableFromHandle(h, &raw)) || !raw) continue;
                    winrt::com_ptr<::IInspectable> ins; ins.attach(raw);
                    void* abi = nullptr;
                    if (FAILED(ins.get()->QueryInterface(winrt::guid_of<FrameworkElement>(), &abi)) || !abi) continue;
                    FrameworkElement trayFe{abi, take_ownership_from_abi};
                    auto parentObj = trayFe.Parent();
                    auto parentFe = parentObj ? parentObj.try_as<FrameworkElement>() : FrameworkElement{nullptr};
                    if (!parentFe) continue;
                    int nc = Media::VisualTreeHelper::GetChildrenCount(parentFe);
                    for (int i = 0; i < nc; ++i) {
                        auto ch = Media::VisualTreeHelper::GetChild(parentFe, i).try_as<FrameworkElement>();
                        pushIfFrame(ch);
                    }
                } catch (...) {}
            }
            for (InstanceHandle h : tbf) {
                try {
                    ::IInspectable* raw = nullptr;
                    if (FAILED(lp->diag->GetIInspectableFromHandle(h, &raw)) || !raw) continue;
                    winrt::com_ptr<::IInspectable> ins; ins.attach(raw);
                    void* abi = nullptr;
                    if (FAILED(ins.get()->QueryInterface(winrt::guid_of<FrameworkElement>(), &abi)) || !abi) continue;
                    FrameworkElement ch{abi, take_ownership_from_abi};
                    pushIfFrame(ch);
                } catch (...) {}
            }

            // 按 ABI 指针去重，并打上唯一临时 Name（XAML Name 默认映射为 UIA AutomationId）
            std::vector<void*> seen;
            for (auto& ch : rawList) {
                try {
                    void* key = winrt::get_abi(ch);
                    bool dup = false;
                    for (void* k : seen) { if (k == key) { dup = true; break; } }
                    if (dup) continue;
                    seen.push_back(key);
                    std::wstring orig = ch.Name().c_str();
                    std::wstring probe = lp->probePrefix + std::to_wstring(lp->cands.size());
                    ch.Name(probe.c_str());
                    lp->cands.push_back(std::make_shared<FrameworkElement>(ch));
                    lp->origNames.push_back(orig);
                    lp->probeNames.push_back(probe);
                } catch (...) {}
            }
        } catch (...) {}
    }

    static void __stdcall RestoreCandidateNamesProc(void* p) {
        auto* lp = static_cast<LocateParam*>(p);
        for (size_t i = 0; i < lp->cands.size(); ++i) {
            try {
                if (lp->cands[i] && *lp->cands[i]) {
                    const wchar_t* rn = (i < lp->origNames.size() && !lp->origNames[i].empty()) ? lp->origNames[i].c_str() : L"TaskbarFrame";
                    (*lp->cands[i]).Name(rn);
                }
            } catch (...) {}
        }
    }

    static void __stdcall BindChosenFrameProc(void* p) {
        auto* lp = static_cast<LocateParam*>(p);
        try {
            if (lp->matchedIndex >= 0 && lp->matchedIndex < static_cast<int>(lp->cands.size())) {
                auto cand = lp->cands[lp->matchedIndex];
                if (cand && *cand) BindFrameAndRepeater(*cand, lp);
            }
        } catch (...) { lp->found = false; }
    }

    // 在 worker 线程（非 UI 线程，无消息钩子重入风险）通过系统 UIA 确认哪个候选 Frame 真正属于目标任务栏 hTargetTray
    static int FindCandidateIndexViaUia(HWND hTargetTray, const std::vector<std::wstring>& probeNames) {
        if (!hTargetTray || probeNames.empty()) return -1;
        int foundIdx = -1;
        IUIAutomation* pUia = nullptr;
        IUIAutomationElement* pTrayEl = nullptr;
        HRESULT hrCoc = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pUia));
        if (FAILED(hrCoc) || !pUia) return -1;

        if (SUCCEEDED(pUia->ElementFromHandle(hTargetTray, &pTrayEl)) && pTrayEl) {
            for (int round = 0; round < 5 && foundIdx < 0; ++round) {
                for (size_t i = 0; i < probeNames.size(); ++i) {
                    if (probeNames[i].empty()) continue;
                    IUIAutomationCondition* pC1 = nullptr;
                    IUIAutomationCondition* pC2 = nullptr;
                    IUIAutomationCondition* pOr = nullptr;
                    IUIAutomationElement* pFound = nullptr;
                    VARIANT v1, v2;
                    VariantInit(&v1); VariantInit(&v2);
                    v1.vt = VT_BSTR; v1.bstrVal = SysAllocString(probeNames[i].c_str());
                    v2.vt = VT_BSTR; v2.bstrVal = SysAllocString(probeNames[i].c_str());
                    if (SUCCEEDED(pUia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v1, &pC1)) && pC1 &&
                        SUCCEEDED(pUia->CreatePropertyCondition(UIA_NamePropertyId, v2, &pC2)) && pC2 &&
                        SUCCEEDED(pUia->CreateOrCondition(pC1, pC2, &pOr)) && pOr) {
                        if (SUCCEEDED(pTrayEl->FindFirst(TreeScope_Descendants, pOr, &pFound)) && pFound) {
                            foundIdx = static_cast<int>(i);
                        }
                    }
                    if (pFound) pFound->Release();
                    if (pOr) pOr->Release();
                    if (pC2) pC2->Release();
                    if (pC1) pC1->Release();
                    VariantClear(&v1); VariantClear(&v2);
                    if (foundIdx >= 0) break;
                }
                if (foundIdx < 0 && round < 4) Sleep(60);
            }
        }
        if (pTrayEl) pTrayEl->Release();
        pUia->Release();
        return foundIdx;
    }

    static bool LocateMainFrame() {
        HWND hTray = GetActiveTrayHwnd();
        if (!hTray || !g_diag) return false;
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return false;
        double scale = static_cast<double>(GetDpiForWindow(hTray)) / 96.0;
        if (scale <= 0.1) scale = 2.0;

        auto snap = std::make_shared<TreeSnapshot>();
        auto watcher = winrt::make_self<Watcher>(snap);
        RunAdviseCall(g_diag, watcher.get(), true);
        RunAdviseCall(g_diag, watcher.get(), false);

        LocateParam lp;
        lp.diag = g_diag;
        lp.snap = snap;
        lp.scale = scale;
        lp.hTargetTray = hTray;
        lp.trayWinWidthPx = static_cast<double>(rcTray.right - rcTray.left);
        lp.probePrefix = L"TMResProbe_" + std::to_wstring(GetTickCount()) + L"_";

        if (!RunOnUiThread(hTray, CollectCandidatesProc, &lp, 6000)) return false;
        if (lp.cands.empty()) return false;

        // 在 UI 线程外的 worker 线程执行 UIA 归属确认，绝不绑错屏幕
        lp.matchedIndex = FindCandidateIndexViaUia(hTray, lp.probeNames);
        if (lp.matchedIndex < 0 && lp.cands.size() == 1) lp.matchedIndex = 0;   // 只有唯一候选时的安全兜底

        RunOnUiThread(hTray, RestoreCandidateNamesProc, &lp, 3000);
        if (lp.matchedIndex >= 0) {
            RunOnUiThread(hTray, BindChosenFrameProc, &lp, 3000);
        }
        return lp.found;
    }

    // 切换到另一块目标任务栏显示时，清除旧的 Frame/Repeater 绑定以便重新按新目标任务栏精确定位
    static void __stdcall ResetFrameStateProc(void* p) {
        (void)p;
        try {
            g_frame = nullptr;
            g_rep = nullptr;
            g_applied = false;
            g_hasBaseline = false;
            g_hasFrameAtomic.store(false);
            g_appliedAtomic.store(false);
        } catch (...) {}
    }

    // ---------------- UI 线程回调：应用原生槽位预留 ----------------
    struct SlotParam {
        double tmLeftPx = 0.0;
        double scale = 2.0;
        double trayLeftScreenPx = 0.0;
        bool ok = false;
        bool frameDead = false;
        long maxBtnRightPx = 0;
        double btnCapUsed = 0.0;
    };

    static void __stdcall SlotApplyProc(void* p) {
        auto* mp = static_cast<SlotParam*>(p);
        mp->ok = false;
        mp->frameDead = false;
        try {
            if (!g_frame || !*g_frame || !g_rep || !*g_rep) {
                // 尝试在现有 Frame 下重找 Repeater
                if (g_frame && *g_frame) {
                    FrameworkElement rep = FindByName(*g_frame, L"TaskbarFrameRepeater", 0, 6);
                    if (!rep) FindRepeaterFallback(*g_frame, rep, 0);
                    g_rep = rep ? std::make_shared<FrameworkElement>(rep) : nullptr;
                }
                if (!g_frame || !*g_frame || !g_rep || !*g_rep) {
                    mp->frameDead = true;
                    g_hasFrameAtomic.store(false);
                    return;
                }
            }

            FrameworkElement frame = *g_frame;
            FrameworkElement rep = *g_rep;
            HWND hTray = GetActiveTrayHwnd();
            RECT rcTray{};
            if (hTray) GetWindowRect(hTray, &rcTray);
            double scale = mp->scale;

            // 1. 首次保存原版基线 + 实测右侧系统区预留宽度（原版最后一个按钮右边缘 -> TaskbarFrame 右边缘）
            //    只在首次绑定或切换目标任务栏（g_hasBaseline 被重置）时测量一次；
            //    同一任务栏上的原地重建/反复开关绝不清除该基线，彻底杜绝在恢复动画未稳定时采到偏大的 g_trayReservePx。
            if (!g_hasBaseline) {
                g_savedRepMargin = rep.Margin();
                g_savedRepMaxWidth = rep.MaxWidth();
                g_savedRepHA = rep.HorizontalAlignment();

                double origMaxRight = 0.0;
                std::vector<FrameworkElement> origBtns;
                CollectAppButtons(frame, origBtns, 0, true);
                for (auto& b : origBtns) {
                    double sx = 0, sw = 0;
                    if (ScreenRectPx(b, scale, sx, sw) && sx >= rcTray.left - 4 && sx <= rcTray.right + 4) {
                        if (sx + sw > origMaxRight) origMaxRight = sx + sw;
                    }
                }
                double frameRightPx = static_cast<double>(rcTray.left) + frame.ActualWidth() * scale;
                double resPx = frameRightPx - origMaxRight;
                // 合理范围护栏：右侧系统区（托盘/时钟等）占宽应在 [120 DIP, 620 DIP] 之间，超出即视为采样异常回退典型值
                if (origMaxRight <= 0.0 || resPx < 120.0 * scale || resPx > 620.0 * scale)
                    resPx = 469.0 * scale;
                g_trayReservePx = resPx;
                g_hasBaseline = true;
            }

            // 2. 目标右边界：TM 窗口左边缘左侧留 12px 安全间距
            double targetRightPx = mp->tmLeftPx - 12.0;
            mp->trayLeftScreenPx = static_cast<double>(rcTray.right) - g_trayReservePx;

            // 3. 在固定安全区间 [zoneLeftPx, targetRightPx] 内原生居中：
            //    - 父容器范围 [parentLeftPx, parentRightPx]，通过左右 Margin 把布局剩余空间精确圈成 [zoneLeftPx, targetRightPx]；
            //    - HorizontalAlignment = Center 后，由 XAML 原生布局器在该剩余空间内居中（按钮少时左右留白对称、不贴左边缘；
            //      按钮多时装满区间且右边缘严格停在 targetRightPx，数学上不会越过 TM 左侧安全线）；
            //    - 参数只取决于屏幕几何与 TM 位置（固定不变），值相等时不写，稳态零属性写入，恢复动画完全由系统一次完成。
            double parentLeftPx = 0.0, parentWPx = 0.0;
            if (!ParentScreenRectPx(rep, scale, parentLeftPx, parentWPx)) {
                double fl = 0.0, fw = 0.0;
                if (ScreenRectPx(frame, scale, fl, fw)) { parentLeftPx = fl; parentWPx = fw; }
                else { parentLeftPx = static_cast<double>(rcTray.left); parentWPx = static_cast<double>(rcTray.right - rcTray.left); }
            }
            double parentRightPx = parentLeftPx + parentWPx;

            // 可用区间左边界取父容器左边缘（不浪费左侧宽度给按钮标签），右边界为 TM 左边缘左侧 12px
            double zoneLeftPx = parentLeftPx;
            double availWpx = targetRightPx - zoneLeftPx;
            if (availWpx < 300.0) {
                // TM 位置尚未落到合理位置（如刚启动/切屏瞬间），跳过本轮写属性避免错误圈定
                mp->ok = true;
                mp->maxBtnRightPx = 0;
                return;
            }

            double mLeftPx = zoneLeftPx - parentLeftPx;
            if (mLeftPx < 0.0) mLeftPx = 0.0;
            double mRightPx = parentRightPx - targetRightPx;
            if (mRightPx < 0.0) mRightPx = 0.0;

            float L_dip = static_cast<float>(mLeftPx / scale);
            float R_dip = static_cast<float>(mRightPx / scale);

            if (rep.HorizontalAlignment() != HorizontalAlignment::Center) {
                try { rep.HorizontalAlignment(HorizontalAlignment::Center); } catch (...) {}
            }
            Thickness m = rep.Margin();
            if (std::abs(m.Left - L_dip) > 0.4f || std::abs(m.Right - R_dip) > 0.4f) {
                try { rep.Margin(Thickness{L_dip, m.Top, R_dip, m.Bottom}); } catch (...) {}
            }

            double repMaxWidthDip = availWpx / scale;
            if (repMaxWidthDip < 150.0) repMaxWidthDip = 150.0;
            double curRepMaxW = rep.MaxWidth();
            if (!std::isfinite(curRepMaxW) || std::abs(curRepMaxW - repMaxWidthDip) > 2.0) {
                try { rep.MaxWidth(repMaxWidthDip); } catch (...) {}
            }

            // 4. 收集当前在屏可见应用按钮，测最右边缘
            std::vector<FrameworkElement> allVis, visBtns;
            CollectAppButtons(frame, allVis, 0, true);
            double maxBtnRight = zoneLeftPx;
            for (auto& b : allVis) {
                double sx = 0, sw = 0;
                if (ScreenRectPx(b, scale, sx, sw) && sw > 10.0 && sx >= rcTray.left - 4 && sx <= rcTray.right + 4) {
                    visBtns.push_back(b);
                    if (sx + sw > maxBtnRight) maxBtnRight = sx + sw;
                }
            }

            // 5. 固定温和上限（常量，永不随 slack 变化）：只给按钮设一次固定 MaxWidth = 126 DIP (252px)，
            // 该值高于 WorkBuddy(230px) / Clash Traffic(234px) 的自然宽，保证短中标签全词；
            // 同时收窄超长网页标题的自然宽，避免超长标题挤占空间。
            // 设好后数值恒定，后续每轮只在值不等（如新打开的窗口）时才写一次，稳态下绝不写属性，
            // 完全交给 Windows 原生 TaskbarCollapsibleLayout 执行一次性恢复动画。
            const double FIXED_BTN_MAX_DIP = 126.0;
            std::vector<FrameworkElement> touched;
            for (auto& b : allVis) {
                try {
                    if (std::abs(b.MaxWidth() - FIXED_BTN_MAX_DIP) > 0.25) {
                        b.MaxWidth(FIXED_BTN_MAX_DIP);
                    }
                    touched.push_back(b);
                } catch (...) {}
            }
            g_touchedBtns = touched;

            // 6. 极端异常保险：布局层面（Margin + Center + MaxWidth）已保证容器右边缘不超过 targetRightPx。
            //    仅在连续 4 轮（约 1 秒）实测按钮视觉右边缘仍越界超过 8px 时才介入收紧一次，
            //    避免把原生开关窗口滑入/滑出动画中 RenderTransform 的瞬态位移误判为越界而打断动画。
            static int s_overflowStreak = 0;
            if (maxBtnRight > targetRightPx + 8.0) s_overflowStreak++;
            else s_overflowStreak = 0;
            if (s_overflowStreak >= 4) {
                s_overflowStreak = 0;
                double overPx = maxBtnRight - targetRightPx;
                double curMW2 = rep.MaxWidth();
                if (!std::isfinite(curMW2) || curMW2 <= 0.0) curMW2 = repMaxWidthDip;
                double newMW = curMW2 - (overPx / scale) - 2.0;
                if (newMW < 150.0) newMW = 150.0;
                if (newMW < curMW2 - 0.5) {
                    try { rep.MaxWidth(newMW); } catch (...) {}
                }
            }

            g_applied = true;
            g_appliedAtomic.store(true);
            mp->maxBtnRightPx = static_cast<long>(std::llround(maxBtnRight));
            mp->btnCapUsed = g_btnCapDip;
            mp->ok = true;
        } catch (...) {
            mp->frameDead = true;
            g_hasFrameAtomic.store(false);
            g_appliedAtomic.store(false);
        }
    }

    // ---------------- UI 线程回调：还原全部属性到原版基线 ----------------
    static void __stdcall SlotRestoreProc(void* p) {
        auto* mp = static_cast<SlotParam*>(p);
        mp->ok = true;
        try {
            // Margin 与 MaxWidth 用 ClearValue 清回样式默认，让按钮宽度随系统开关窗自然更新；
            // 注意 HorizontalAlignment 不能直接 ClearValue：部分任务栏实例清回默认 Stretch 且系统因内部缓存
            // dirty-check 不重算 Margin 时会停在 Margin=0 左排（x=0 贴边）。故按系统任务栏对齐设置显式恢复原生对齐。
            if (g_rep && *g_rep) {
                try { (*g_rep).ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                try { (*g_rep).ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                bool alignLeft = false;
                try {
                    DWORD alVal = 1, cbAl = sizeof(alVal);
                    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                                     L"TaskbarAl", RRF_RT_REG_DWORD, nullptr, &alVal, &cbAl) == ERROR_SUCCESS) {
                        alignLeft = (alVal == 0);
                    }
                } catch (...) {}
                try { (*g_rep).HorizontalAlignment(alignLeft ? HorizontalAlignment::Left : HorizontalAlignment::Center); } catch (...) {}
            }

            // 清除所有应用按钮（含当前视觉树内与本轮改过的）的本地 MaxWidth，恢复样式默认 180 DIP
            std::vector<FrameworkElement> toClear = g_touchedBtns;
            if (g_frame && *g_frame) {
                std::vector<FrameworkElement> treeBtns;
                CollectAppButtons(*g_frame, treeBtns, 0, false);
                toClear.insert(toClear.end(), treeBtns.begin(), treeBtns.end());
            }
            for (auto& b : toClear) {
                try { b.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
            }
            g_touchedBtns.clear();
            g_applied = false;
            g_appliedAtomic.store(false);
            g_cleanedBtnCapsOnce = false;
            g_btnCapDip = 180.0;
            g_lastBtnCount = -1;
            g_tryFullCapPending = true;
            mp->ok = true;
        } catch (...) {
            g_applied = false;
            g_appliedAtomic.store(false);
            g_cleanedBtnCapsOnce = false;
            mp->ok = true;
        }
    }

    struct WorkerCtx {
        HANDLE hTmProc = nullptr;
        DWORD cachedTmPid = 0;
        LONG lastTmHb = -1;
        ULONGLONG lastTmHbTick = 0;
        ULONGLONG lastLocateFailTick = 0;
    };

    static void WorkerOneStep(SharedMemClient* shm, WorkerCtx* ctx) {
        __try {
            HWND hTrayNow = FindWindowW(L"Shell_TrayWnd", nullptr);
            DWORD curTrayPid = 0;
            if (hTrayNow) GetWindowThreadProcessId(hTrayNow, &curTrayPid);
            bool isCurrentExplorer = (curTrayPid == GetCurrentProcessId());
            if (!isCurrentExplorer) {
                // 当前进程已不是任务栏宿主（如 explorer 重启）：不再写共享内存，本地状态作废即可
                g_appliedAtomic.store(false);
                return;
            }
            if (!shm->OpenExisting()) return;

            TMReserveShared* sh = shm->p;
            if (!sh) return;
            if (sh->magic != TM_SHARED_MAGIC || sh->version != TM_SHARED_VERSION) {
                if (g_appliedAtomic.load()) {
                    SlotParam rp;
                    RunOnUiThread(hTrayNow, SlotRestoreProc, &rp, 4000);
                }
                return;
            }

            // 解析主程序指定的目标任务栏句柄（主屏或副屏）；校验必须是当前 explorer 的任务栏窗口
            LONG lo = InterlockedCompareExchange(&sh->taskbarHwndLo, 0, 0);
            LONG hi = InterlockedCompareExchange(&sh->taskbarHwndHi, 0, 0);
            ULONG_PTR hVal = (static_cast<ULONG_PTR>(static_cast<unsigned long>(hi)) << 32) | static_cast<unsigned long>(lo);
            HWND hTargetTray = reinterpret_cast<HWND>(hVal);
            auto isExplorerTrayWnd = [](HWND h) -> bool {
                if (!h || !IsWindow(h)) return false;
                DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
                if (pid != GetCurrentProcessId()) return false;
                wchar_t cls[128] = {};
                GetClassNameW(h, cls, 128);
                return (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0);
            };
            if (!isExplorerTrayWnd(hTargetTray)) hTargetTray = hTrayNow;

            // 若 TM 显示位置从主屏切到了副屏（或反向切换），先把上一块任务栏还原干净，再切到新目标任务栏
            static HWND s_constrainedTray = nullptr;
            if (s_constrainedTray != nullptr && s_constrainedTray != hTargetTray) {
                if (g_appliedAtomic.load()) {
                    SlotParam rpOld;
                    RunOnUiThread(s_constrainedTray, SlotRestoreProc, &rpOld, 4000);
                }
                if (g_hasFrameAtomic.load()) {
                    RunOnUiThread(hTargetTray, ResetFrameStateProc, nullptr, 4000);
                }
                ctx->lastLocateFailTick = 0;
            }
            s_constrainedTray = hTargetTray;
            g_activeTrayHwnd = hTargetTray;

            InterlockedExchange(&sh->explorerPid, static_cast<LONG>(GetCurrentProcessId()));
            InterlockedIncrement(&sh->dllHeartbeat);

            LONG tmPid = InterlockedCompareExchange(&sh->tmPid, 0, 0);
            LONG tmHb = InterlockedCompareExchange(&sh->tmHeartbeat, 0, 0);
            if (tmHb != ctx->lastTmHb) { ctx->lastTmHb = tmHb; ctx->lastTmHbTick = GetTickCount64(); }
            bool hbFresh = (ctx->lastTmHbTick != 0) && ((GetTickCount64() - ctx->lastTmHbTick) < 2000);

            bool procAlive = true;
            if (tmPid > 0) {
                if (ctx->cachedTmPid != static_cast<DWORD>(tmPid)) {
                    if (ctx->hTmProc) { CloseHandle(ctx->hTmProc); ctx->hTmProc = nullptr; }
                    ctx->hTmProc = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(tmPid));
                    ctx->cachedTmPid = static_cast<DWORD>(tmPid);
                }
                if (ctx->hTmProc) procAlive = (WaitForSingleObject(ctx->hTmProc, 0) == WAIT_TIMEOUT);
            } else {
                procAlive = false;
            }

            bool tmAlive = procAlive && hbFresh;
            LONG enabled = InterlockedCompareExchange(&sh->enabled, 0, 0);
            LONG reqWidth = InterlockedCompareExchange(&sh->reserveWidthPx, 0, 0);
            LONG tmLeftPx = InterlockedCompareExchange(&sh->tmLeftPx, 0, 0);
            RECT rcTray{};
            GetWindowRect(hTargetTray, &rcTray);
            bool posSane = (tmLeftPx > rcTray.left + 100 && tmLeftPx < rcTray.right - reqWidth + 20);
            bool wantEnable = (enabled == 1 && tmAlive && reqWidth >= 40 && reqWidth < 3000 && posSane);

            if (wantEnable) {
                if (!g_hasFrameAtomic.load()) {
                    if (GetTickCount64() - ctx->lastLocateFailTick > 2000) {
                        bool okLoc = LocateMainFrame();
                        if (!okLoc) {
                            ctx->lastLocateFailTick = GetTickCount64();
                            InterlockedExchange(&sh->dllStatus, 4);
                            return;
                        }
                    } else {
                        InterlockedExchange(&sh->dllStatus, 4);
                        return;
                    }
                }

                SlotParam sp;
                sp.tmLeftPx = static_cast<double>(tmLeftPx);
                double scale = static_cast<double>(GetDpiForWindow(hTargetTray)) / 96.0;
                sp.scale = scale > 0.1 ? scale : 2.0;
                bool ran = RunOnUiThread(hTargetTray, SlotApplyProc, &sp, 5000);
                if (ran && sp.ok) {
                    InterlockedExchange(&sh->slotLeftScreen, sp.maxBtnRightPx);
                    InterlockedExchange(&sh->slotTrayLeft, static_cast<LONG>(std::llround(sp.trayLeftScreenPx)));
                    InterlockedExchange(&sh->dllStatus, 2);
                } else {
                    InterlockedExchange(&sh->dllStatus, 4);
                    if (sp.frameDead) {
                        g_hasFrameAtomic.store(false);
                        ctx->lastLocateFailTick = 0;
                    }
                }
            } else {
                if (g_appliedAtomic.load()) {
                    SlotParam rp;
                    RunOnUiThread(hTargetTray, SlotRestoreProc, &rp, 4000);
                }
                InterlockedExchange(&sh->dllStatus, 3);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static DWORD WINAPI ReserveWorkerThread(LPVOID) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SharedMemClient* shm = new SharedMemClient();
        WorkerCtx* ctx = new WorkerCtx();

        for (;;) {
            Sleep(250);
            try {
                WorkerOneStep(shm, ctx);
            } catch (...) {}
        }
        return 0;
    }

    // ---------------- TAP COM 对象与 ixde 接入 ----------------
    class TapObject : public winrt::implements<TapObject, IObjectWithSite, winrt::non_agile> {
    public:
        HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override try {
            if (!pUnkSite) return S_OK;
            com_ptr<IXamlDiagnostics> diag;
            HRESULT hr = pUnkSite->QueryInterface(__uuidof(IXamlDiagnostics), diag.put_void());
            if (FAILED(hr) || !diag) return S_OK;

            static std::atomic<bool> started{false};
            bool expected = false;
            if (started.compare_exchange_strong(expected, true)) {
                g_diag = diag;
                HANDLE hThread = CreateThread(nullptr, 0, ReserveWorkerThread, nullptr, 0, nullptr);
                if (hThread) CloseHandle(hThread);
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
            auto obj = winrt::make_self<T>();
            return obj.as(riid, ppvObject);
        } catch (...) {
            return E_FAIL;
        }
        HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override {
            return S_OK;
        }
    };

    using PFN_IXDE = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

    static HRESULT SafeCallIxde(PFN_IXDE fn, const wchar_t* loc) {
        HRESULT hr = E_FAIL;
        __try {
            hr = fn(L"VisualDiagConnection1", GetCurrentProcessId(), L"", loc, CLSID_TMReserveTap, nullptr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            hr = static_cast<HRESULT>(0xE0000002);
        }
        return hr;
    }

    static DWORD WINAPI InitThreadProc(LPVOID) {
        Sleep(400);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        winrt::com_ptr<IClassFactory> factory = winrt::make_self<SimpleFactory<TapObject>>();
        DWORD cookie = 0;
        CoRegisterClassObject(CLSID_TMReserveTap, factory.get(), CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &cookie);

        HMODULE wux = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!wux) return 1;
        auto ixde = reinterpret_cast<PFN_IXDE>(GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
        if (!ixde) return 1;

        wchar_t location[MAX_PATH]{};
        GetModuleFileNameW(g_hModule, location, MAX_PATH);
        SafeCallIxde(ixde, location);
        return 0;
    }
} // namespace

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try {
    if (rclsid == CLSID_TMReserveTap) {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        auto fac = winrt::make_self<SimpleFactory<TapObject>>();
        return fac.as(riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
} catch (...) {
    return E_FAIL;
}

STDAPI DllCanUnloadNow() {
    return S_FALSE;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, InitThreadProc, nullptr, 0, nullptr);
        if (hThread) CloseHandle(hThread);
    }
    return TRUE;
}
