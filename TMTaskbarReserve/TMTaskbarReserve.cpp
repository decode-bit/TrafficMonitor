// TMTaskbarReserve.cpp
// 随 TrafficMonitor 同目录分发的 Windows 11 任务栏原生最小干预槽位预留模块（原生居中·未占满零干预版）。
//
// 设计原则（把 TM 当作安静的常驻邻居，绝不破坏 Windows 原生任务栏细节与布局）：
//   1. 永远不修改 TaskbarFrameRepeater 的 Margin 和 HorizontalAlignment（保持 ClearValue 后的系统原生居中）。
//   2. 永远不修改任何 Taskbar.TaskListButton 的 MaxWidth（保持系统原生宽松上限，未占满时 100% 原生全词显示）。
//   3. 永远不修改外层 Taskbar.TaskbarFrame 及其背景容器（磨砂背景全宽连续无断层）。
//   4. 只对整行按钮容器 TaskbarFrameRepeater 设置一个【固定不变的对称安全 MaxWidth 上限】：
//      - 有 TM 屏：对称半宽 = (TM 左边缘 - 12px) - 原生居中中心，故 MaxWidth = 2 * 对称半宽。
//      - 无 TM 屏：对称半宽 = (本屏托盘/时钟最左元素左边缘 - 12px) - 原生居中中心。
//      当按钮群自然总宽小于该上限时（任务栏未占满），容器按内容自然宽度收缩并在正中心居中，
//      与退出 TM 后的原生状态完全一致（其他按钮位置、宽度、标签零影响）。
//      只有当按钮多到自然总宽会越过右红线时，容器宽度才被该固定上限约束，内部由 Windows 原生
//      TaskbarCollapsibleLayout 按系统原生档位自行收纳，右边缘绝不越过 TM / 托盘 / 时钟前 12px 安全线。
//   5. 双屏同时受管、幂等写入：稳态下 MaxWidth 数值不变则绝不调用 setter，属性写入趋近于零，
//      窗口开关、收紧与恢复动画 100% 由 Windows 原生布局器一次完成，无外部蠕动闭环。
//   6. 关闭任务栏窗口、关闭配置或 TM 退出：对全部受管任务栏 ClearValue 清除全部本地值，恢复纯原生。
//
// 安全与还原：
//   - 所有 XAML 属性读写均通过 WH_CALLWNDPROC + SendMessageTimeout 封送到各任务栏 UI 线程执行；
//   - 不修改任何注册表项（TaskbarGlomLevel、TaskbarAl 等一概不碰）。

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

    // 单块任务栏的独立绑定与状态（支持主屏 + 副屏同时受管，仅 worker 线程持有生命周期，UI 回调串行访问）
    struct BarState {
        HWND hTray = nullptr;
        std::shared_ptr<FrameworkElement> frame = nullptr;
        std::shared_ptr<FrameworkElement> rep = nullptr;
        std::vector<FrameworkElement> touchedBtns;
        Thickness savedMargin{};
        HorizontalAlignment savedHA = HorizontalAlignment::Stretch;
        double savedMaxW = (std::numeric_limits<double>::infinity)();
        bool hasBaseline = false;
        bool applied = false;
        double marginFixDip = 0.0;        // TM 屏 Margin.Right 静态几何校准偏移（DIP，收敛后恒不变）
        double marginCenterFixDip = 0.0;  // 无 TM 屏对称 Margin 静态几何校准偏移（DIP）
        int marginErrRounds = 0;          // 连续偏差轮数（避开动画瞬态，防误校准）
        double cachedSysLeftPx = 0.0;     // 缓存的本屏托盘/时钟最左元素屏幕 X
        ULONGLONG sysLeftTick = 0;
        ULONGLONG lastLocateTryTick = 0;
        double nativeMaxW = -1.0;         // ClearValue 后的原生 MaxWidth（DIP，inf 表示无限）
        bool cleanedNativeOnce = false;   // 本次绑定是否已执行彻底 ClearValue 洗净
        ULONGLONG lastLogTick = 0;        // 探针日志限流时间戳
        double cachedReserveRpx = 0.0;    // 实测推算的 TaskbarCollapsibleLayout 右侧系统区预留宽 R（像素）
        double cachedSysFrameX = 0.0;     // 实测 SystemTray.SystemTrayFrame 屏幕左边缘
        double cachedSysFrameW = 0.0;     // 实测 SystemTray.SystemTrayFrame 屏幕宽度
    };
    static std::vector<BarState*> g_bars;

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

    // 为指定任务栏窗口精确定位并绑定主 Frame 与 Repeater（结果写入 bar，不与其他屏互相覆盖）
    static bool LocateMainFrameForTray(HWND hTray, BarState* bar) {
        if (!bar) return false;
        if (!hTray || !g_diag) return false;
        g_activeTrayHwnd = hTray;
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
        lp.probePrefix = L"TMResProbe_" + std::to_wstring(GetTickCount()) + L"_" + std::to_wstring(reinterpret_cast<ULONG_PTR>(hTray) & 0xFFFF) + L"_";

        bool colOk = RunOnUiThread(hTray, CollectCandidatesProc, &lp, 6000);
        if (!colOk || lp.cands.empty()) {
            if (!lp.cands.empty()) RunOnUiThread(hTray, RestoreCandidateNamesProc, &lp, 3000);
            return false;
        }

        // 在 worker 线程外通过 UIA 确认候选归属，绝不绑错屏幕
        lp.matchedIndex = FindCandidateIndexViaUia(hTray, lp.probeNames);
        if (lp.matchedIndex < 0 && lp.cands.size() == 1) {
            // 只有 1 个候选时仍需 UIA 确认它不属于另一块任务栏，防止副屏未就绪时误绑主屏
            HWND hMain = FindWindowW(L"Shell_TrayWnd", nullptr);
            bool sameHwnd = (hTray == hMain);
            if (sameHwnd) lp.matchedIndex = 0;
        }

        RunOnUiThread(hTray, RestoreCandidateNamesProc, &lp, 3000);
        if (lp.matchedIndex >= 0) {
            RunOnUiThread(hTray, BindChosenFrameProc, &lp, 3000);
        }
        if (lp.found && g_frame && *g_frame && g_rep && *g_rep) {
            bar->frame = g_frame;
            bar->rep = g_rep;
            bar->touchedBtns.clear();
            bar->hasBaseline = false;
            bar->applied = false;
            bar->marginErrRounds = 0;
            bar->marginFixDip = 0.0;
            bar->marginCenterFixDip = 0.0;
            bar->cleanedNativeOnce = false;
            g_frame = nullptr;
            g_rep = nullptr;
            g_hasFrameAtomic.store(false);
            g_appliedAtomic.store(false);
            return true;
        }
        g_frame = nullptr;
        g_rep = nullptr;
        return false;
    }

    static void ProbeLog(const std::wstring& msg) try {
        wchar_t tmpDir[MAX_PATH] = {};
        if (!GetTempPathW(MAX_PATH, tmpDir)) return;
        std::wstring full = std::wstring(tmpDir) + L"TMReserveMinimal.log";
        HANDLE h = CreateFileW(full.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        SYSTEMTIME st{}; GetLocalTime(&st);
        wchar_t line[4096];
        _snwprintf_s(line, 4096, _TRUNCATE, L"[%02d:%02d:%02d.%03d] %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg.c_str());
        int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
        if (bytes > 1) {
            std::vector<char> buf(bytes);
            WideCharToMultiByte(CP_UTF8, 0, line, -1, buf.data(), bytes, nullptr, nullptr);
            DWORD wr = 0;
            WriteFile(h, buf.data(), static_cast<DWORD>(bytes - 1), &wr, nullptr);
        }
        CloseHandle(h);
    } catch (...) {}

    static std::wstring ShortName(const FrameworkElement& el) {
        std::wstring cn = SafeClassName(el);
        if (cn == L"Taskbar.TaskListButtonPanel") return L"StartPanel";
        try {
            std::wstring nm(el.Name().c_str());
            if (nm.find(L"Start") != std::wstring::npos) return L"StartBtn";
        } catch (...) {}
        return L"AppBtn";
    }

    // 收集整行排布元素（开始按钮面板 + 所有可见应用按钮），按屏幕左边缘排序，用于测量整行跨度与中心
    static void CollectRowItems(const FrameworkElement& root, std::vector<FrameworkElement>& out, int depth) {
        if (!root || depth > 9) return;
        std::wstring cn = SafeClassName(root);
        if (cn == L"Taskbar.TaskListButton" || cn == L"Taskbar.TaskListButtonPanel") {
            try {
                if (root.Visibility() == Visibility::Visible && root.ActualWidth() > 5.0)
                    out.push_back(root);
            } catch (...) {}
            return;
        }
        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return; }
        for (int i = 0; i < n && i < 50; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch) CollectRowItems(ch, out, depth + 1);
            } catch (...) {}
        }
    }

    struct ItemRect { std::wstring label; long x; long w; };

    static std::vector<ItemRect> SnapshotRowItems(const FrameworkElement& frame, double scale, double rcLeft, double rcRight, long& outMinL, long& outMaxR) {
        std::vector<ItemRect> res;
        outMinL = 0; outMaxR = 0;
        if (!frame) return res;
        std::vector<FrameworkElement> items;
        CollectRowItems(frame, items, 0);
        for (auto& el : items) {
            double sx = 0.0, sw = 0.0;
            if (ScreenRectPx(el, scale, sx, sw) && sw > 5.0 && sx >= rcLeft - 40.0 && sx <= rcRight + 40.0) {
                ItemRect r{ ShortName(el), static_cast<long>(std::llround(sx)), static_cast<long>(std::llround(sw)) };
                res.push_back(r);
            }
        }
        for (size_t i = 0; i < res.size(); ++i) {
            for (size_t j = i + 1; j < res.size(); ++j) {
                if (res[j].x < res[i].x) { ItemRect t = res[i]; res[i] = res[j]; res[j] = t; }
            }
        }
        if (!res.empty()) {
            outMinL = res.front().x;
            outMaxR = res.back().x + res.back().w;
            for (auto& r : res) {
                if (r.x < outMinL) outMinL = r.x;
                if (r.x + r.w > outMaxR) outMaxR = r.x + r.w;
            }
        }
        return res;
    }

    static bool FindSysTrayFrameRect(const FrameworkElement& root, double scale, double& outX, double& outW, int depth) {
        if (!root || depth > 10) return false;
        std::wstring cn = SafeClassName(root);
        if (cn == L"SystemTray.SystemTrayFrame" || cn.find(L"SystemTrayFrame") != std::wstring::npos) {
            if (ScreenRectPx(root, scale, outX, outW) && outW > 40.0 && outW < 2000.0) return true;
        }
        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return false; }
        for (int i = 0; i < n && i < 40; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch && FindSysTrayFrameRect(ch, scale, outX, outW, depth + 1)) return true;
            } catch (...) {}
        }
        return false;
    }

    static std::wstring FormatSnap(const std::vector<ItemRect>& v) {
        std::wstring s;
        for (size_t i = 0; i < v.size(); ++i) {
            if (i) s += L" ";
            s += v[i].label + L"[" + std::to_wstring(v[i].x) + L"," + std::to_wstring(v[i].w) + L"]";
        }
        return s;
    }

    static double DMax(double a, double b) { return (a > b) ? a : b; }
    static double DMin(double a, double b) { return (a < b) ? a : b; }

    // worker 线程调用：通过 UIA 读取该任务栏右侧系统区（SystemTray.* 按钮：托盘箭头/图标/输入法/网络音量/时钟）
    // 最左侧元素的真实屏幕左边缘 X，作为无 TM 屏的右边界硬保护线。要求单个元素宽 <= 400px 以排除全宽面板容器。
    static double QueryTraySystemLeftPx(HWND hTray) {
        if (!hTray || !IsWindow(hTray)) return 0.0;
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return 0.0;
        double minX = 0.0;
        static IUIAutomation* s_pUia = nullptr; // 仅 worker 单线程使用
        if (!s_pUia) {
            HRESULT hrUia = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s_pUia));
            if (FAILED(hrUia) || !s_pUia) { s_pUia = nullptr; return 0.0; }
        }
        IUIAutomationElement* pTrayEl = nullptr;
        IUIAutomationCondition* pCond = nullptr;
        IUIAutomationElementArray* pArr = nullptr;
        try {
            if (SUCCEEDED(s_pUia->ElementFromHandle(hTray, &pTrayEl)) && pTrayEl) {
                VARIANT v;
                VariantInit(&v);
                v.vt = VT_I4;
                v.lVal = 50000; // UIA_ButtonControlTypeId (Button)
                if (SUCCEEDED(s_pUia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &pCond)) && pCond) {
                    if (SUCCEEDED(pTrayEl->FindAll(TreeScope_Descendants, pCond, &pArr)) && pArr) {
                        int len = 0;
                        pArr->get_Length(&len);
                        for (int i = 0; i < len && i < 200; ++i) {
                            IUIAutomationElement* pEl = nullptr;
                            if (SUCCEEDED(pArr->GetElement(i, &pEl)) && pEl) {
                                BSTR bstrCls = nullptr;
                                RECT rc{};
                                if (SUCCEEDED(pEl->get_CurrentClassName(&bstrCls)) && bstrCls) {
                                    if (wcsncmp(bstrCls, L"SystemTray.", 11) == 0) {
                                        if (SUCCEEDED(pEl->get_CurrentBoundingRectangle(&rc))) {
                                            int w = static_cast<int>(rc.right - rc.left);
                                            if (w >= 10 && w <= 400 && rc.left > rcTray.left && rc.left < rcTray.right) {
                                                if (minX <= 0.0 || rc.left < minX) minX = static_cast<double>(rc.left);
                                            }
                                        }
                                    }
                                }
                                if (bstrCls) SysFreeString(bstrCls);
                                pEl->Release();
                            }
                        }
                    }
                }
            }
        } catch (...) {
            minX = 0.0;
        }
        if (pArr) pArr->Release();
        if (pCond) pCond->Release();
        if (pTrayEl) pTrayEl->Release();
        return minX;
    }

    struct BarApplyParam {
        BarState* bar = nullptr;
        bool isTmBar = false;
        double targetRightPx = 0.0;   // 调用方算好的右红线：TM 屏为 tmLeft-12；无 TM 屏为 sysLeft-12
        double scale = 2.0;
        bool ok = false;
        bool frameDead = false;
        long maxBtnRightPx = 0;
        long trayLeftScreenPx = 0;
    };

    // ---------------- UI 线程回调：对单块任务栏执行固定参数排布 ----------------
    static void __stdcall SlotApplyBarProc(void* p) {
        auto* ap = static_cast<BarApplyParam*>(p);
        ap->ok = false;
        ap->frameDead = false;
        try {
            BarState* bar = ap->bar;
            if (!bar || !bar->frame || !*bar->frame || !bar->rep || !*bar->rep) {
                ap->frameDead = true;
                return;
            }
            g_activeTrayHwnd = bar->hTray;
            g_frame = bar->frame;
            g_rep = bar->rep;

            FrameworkElement frame = *bar->frame;
            FrameworkElement rep = *bar->rep;
            try {
                (void)frame.ActualWidth();
                (void)rep.ActualWidth();
            } catch (...) {
                ap->frameDead = true;
                return;
            }

            RECT rcTray{};
            if (!GetWindowRect(bar->hTray, &rcTray)) return;
            double scale = ap->scale > 0.1 ? ap->scale : 2.0;
            double targetRightPx = ap->targetRightPx;

            bool didClean = false;
            std::vector<ItemRect> snapNat;
            long natMinL = 0, natMaxR = 0;
            std::wstring natMarginStr, natHaStr;

            // 1. 首次绑定（或 frame 重建后重新绑定）：彻底 ClearValue 洗净之前所有本地属性，恢复纯原生
            if (!bar->cleanedNativeOnce) {
                try { rep.ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                try { rep.ClearValue(FrameworkElement::HorizontalAlignmentProperty()); } catch (...) {}
                try { rep.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}

                std::vector<FrameworkElement> allBtns;
                try { CollectAppButtons(frame, allBtns, 0, false); } catch (...) {}
                for (auto& b : bar->touchedBtns) allBtns.push_back(b);
                for (auto& b : allBtns) {
                    try { b.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                }
                bar->touchedBtns.clear();

                try { bar->nativeMaxW = rep.MaxWidth(); } catch (...) { bar->nativeMaxW = (std::numeric_limits<double>::infinity)(); }
                try {
                    Thickness nm = rep.Margin();
                    natMarginStr = std::to_wstring(nm.Left) + L"," + std::to_wstring(nm.Right) + L"," + std::to_wstring(nm.Top) + L"," + std::to_wstring(nm.Bottom);
                } catch (...) {}
                try { natHaStr = std::to_wstring(static_cast<int>(rep.HorizontalAlignment())); } catch (...) {}

                snapNat = SnapshotRowItems(frame, scale, rcTray.left, rcTray.right, natMinL, natMaxR);
                bar->hasBaseline = true;
                bar->cleanedNativeOnce = true;
                didClean = true;
            }

            // 2. 计算固定对称 MaxWidth 上限：必须给 MaxWidth 加回 TaskbarCollapsibleLayout 内部扣除的右侧系统区预留宽 R
            //    使「MaxWidth - R」恰好等于以屏幕中心对称的安全总宽 B = 2*(targetRightPx - pCenter)
            double pCenter = (static_cast<double>(rcTray.left) + static_cast<double>(rcTray.right)) / 2.0;
            double B_px = DMax(300.0, 2.0 * (targetRightPx - pCenter));

            // 测量该屏 SystemTray.SystemTrayFrame 屏幕位置（缓存，跟随托盘更新）
            if (bar->cachedSysFrameX <= 0.0 || (GetTickCount64() - bar->sysLeftTick > 4000)) {
                double fx = 0.0, fw = 0.0;
                if (FindSysTrayFrameRect(frame, scale, fx, fw, 0)) {
                    bar->cachedSysFrameX = fx;
                    bar->cachedSysFrameW = fw;
                }
            }
            double R_px = 0.0;
            if (bar->cachedSysFrameX > rcTray.left + 100.0 && bar->cachedSysFrameX < rcTray.right - 50.0) {
                // 托盘面板左边缘到任务栏右边缘的距离
                R_px = static_cast<double>(rcTray.right) - bar->cachedSysFrameX;
            }
            // 结合紧凑态公式（容器右边缘 - 按钮右边缘 = R_real）做下界保护：主屏实测约 874px，托盘面板约 758px 起
            double minR = (bar->cachedSysFrameW > 0.0) ? (bar->cachedSysFrameW + 80.0) : ((rcTray.right - rcTray.left) * 0.22);
            R_px = DMax(R_px, minR);
            R_px = DMin(R_px, (rcTray.right - rcTray.left) * 0.4);
            bar->cachedReserveRpx = R_px;

            // 让预算 B_used = MaxWpx - R_real 略小于 B_px（保守减 40px 余量），保证绝不先伸过红线再紧凑
            double maxWpx = DMax(600.0, B_px + R_px - 40.0);
            double safeMaxWDip = maxWpx / scale;

            // 3. 只写 rep.MaxWidth（幂等，稳态值不变绝不调用 setter）；Margin / HA / 单个按钮 MaxWidth 绝不触碰！
            bool nativeIsInf = std::isinf(bar->nativeMaxW);
            bool nativeTighter = (!nativeIsInf && bar->nativeMaxW <= safeMaxWDip);
            if (nativeTighter) {
                double curW = 0.0;
                try { curW = rep.MaxWidth(); } catch (...) {}
                if (!std::isinf(bar->nativeMaxW) && (std::isinf(curW) || std::abs(curW - bar->nativeMaxW) > 0.25)) {
                    try { rep.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                }
            } else {
                double curW = 0.0;
                try { curW = rep.MaxWidth(); } catch (...) { curW = (std::numeric_limits<double>::infinity)(); }
                if (std::isinf(curW) || std::abs(curW - safeMaxWDip) > 0.25) {
                    try { rep.MaxWidth(safeMaxWDip); } catch (...) {}
                }
            }

            long curMinL = 0, curMaxR = 0;
            std::vector<ItemRect> snapCur = SnapshotRowItems(frame, scale, rcTray.left, rcTray.right, curMinL, curMaxR);
            double repSX = 0.0, repSW = 0.0;
            ScreenRectPx(rep, scale, repSX, repSW);

            ULONGLONG nowT = GetTickCount64();
            if (didClean) {
                std::wstring m1 = L"NAT-CLEAN hTray=" + std::to_wstring(reinterpret_cast<ULONG_PTR>(bar->hTray)) +
                    L" isTm=" + (ap->isTmBar ? L"1" : L"0") +
                    L" nativeMaxW=" + std::to_wstring(bar->nativeMaxW) +
                    L" natMargin=" + natMarginStr + L" natHA=" + natHaStr +
                    L" repX=" + std::to_wstring(static_cast<long>(std::llround(repSX))) +
                    L" repW=" + std::to_wstring(static_cast<long>(std::llround(repSW))) +
                    L" rowSpan=[" + std::to_wstring(natMinL) + L"," + std::to_wstring(natMaxR) + L"]";
                ProbeLog(m1);
                ProbeLog(L"NAT-ITEMS: " + FormatSnap(snapNat));
            }
            if (didClean || (nowT - bar->lastLogTick > 3000)) {
                bar->lastLogTick = nowT;
                std::wstring diffStr;
                if (didClean && snapNat.size() == snapCur.size()) {
                    for (size_t i = 0; i < snapNat.size(); ++i) {
                        diffStr += L" d(" + std::to_wstring(snapCur[i].x - snapNat[i].x) + L"," + std::to_wstring(snapCur[i].w - snapNat[i].w) + L")";
                    }
                }
                std::wstring m2 = std::wstring(didClean ? L"AFTER-FIXED-MAXW" : L"STEADY") +
                    L" isTm=" + (ap->isTmBar ? L"1" : L"0") +
                    L" targetRight=" + std::to_wstring(static_cast<long>(targetRightPx)) +
                    L" pCenter=" + std::to_wstring(static_cast<long>(pCenter)) +
                    L" maxWpx=" + std::to_wstring(static_cast<long>(std::llround(safeMaxWDip * scale))) + L" Rpx=" + std::to_wstring(static_cast<long>(R_px)) + L" sysFrameX=" + std::to_wstring(static_cast<long>(bar->cachedSysFrameX)) + L" sysFrameW=" + std::to_wstring(static_cast<long>(bar->cachedSysFrameW)) +
                    L" rowSpan=[" + std::to_wstring(curMinL) + L"," + std::to_wstring(curMaxR) + L"]" +
                    L" rowCenter=" + std::to_wstring((curMinL + curMaxR) / 2) +
                    (didClean ? (L" DIFF(dX,dW):" + diffStr) : L"") +
                    L" items: " + FormatSnap(snapCur);
                ProbeLog(m2);
            }

            bar->applied = true;
            ap->ok = true;
            ap->maxBtnRightPx = curMaxR;
            ap->trayLeftScreenPx = static_cast<long>(std::llround(targetRightPx));
        } catch (...) {
            ap->frameDead = true;
        }
    }

    // ---------------- UI 线程回调：将指定任务栏完整还原为首次绑定时保存的原生状态 ----------------
    static void __stdcall SlotRestoreBarProc(void* p) {
        auto* bar = static_cast<BarState*>(p);
        if (!bar) return;
        try {
            g_activeTrayHwnd = bar->hTray;
            if (bar->rep && *bar->rep) {
                FrameworkElement rep = *bar->rep;
                try { rep.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                try { rep.ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                try { rep.ClearValue(FrameworkElement::HorizontalAlignmentProperty()); } catch (...) {}
            }
            std::vector<FrameworkElement> toClear = bar->touchedBtns;
            if (bar->frame && *bar->frame) {
                try { CollectAppButtons(*bar->frame, toClear, 0, false); } catch (...) {}
            }
            for (auto& b : toClear) {
                try { b.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
            }
        } catch (...) {}
        bar->applied = false;
        bar->hasBaseline = false;
        bar->cleanedNativeOnce = false;
        bar->nativeMaxW = -1.0;
        bar->touchedBtns.clear();
        g_frame = nullptr;
        g_rep = nullptr;
        ProbeLog(L"RESTORE-CLEAR: all local values cleared on tray=" + std::to_wstring(reinterpret_cast<ULONG_PTR>(bar->hTray)));
    }

    struct WorkerCtx {
        HANDLE hTmProc = nullptr;
        DWORD cachedTmPid = 0;
        LONG lastTmHb = -1;
        ULONGLONG lastTmHbTick = 0;
        ULONGLONG lastLocateFailTick = 0;
    };

    struct EnumTrayCtx {
        DWORD pid;
        std::vector<HWND>* out;
    };
    static BOOL CALLBACK EnumSecondaryTrayProc(HWND h, LPARAM l) {
        auto* ctx = reinterpret_cast<EnumTrayCtx*>(l);
        if (!h || !IsWindowVisible(h)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != ctx->pid) return TRUE;
        wchar_t cls[128] = {};
        GetClassNameW(h, cls, 128);
        if (wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
            bool dup = false;
            for (HWND e : *ctx->out) { if (e == h) { dup = true; break; } }
            if (!dup) ctx->out->push_back(h);
        }
        return TRUE;
    }

    static void CollectAllTrays(std::vector<HWND>& out) {
        out.clear();
        HWND hMain = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (hMain && IsWindow(hMain)) out.push_back(hMain);
        EnumTrayCtx ctx{ GetCurrentProcessId(), &out };
        EnumWindows(EnumSecondaryTrayProc, reinterpret_cast<LPARAM>(&ctx));
    }

    static void ReleaseBarBindingsOnly(BarState* bar) {
        if (!bar) return;
        bar->frame = nullptr;
        bar->rep = nullptr;
        bar->touchedBtns.clear();
        bar->hasBaseline = false;
        bar->applied = false;
        bar->cleanedNativeOnce = false;
    }

    static void WorkerOneStep(SharedMemClient* shm, WorkerCtx* ctx) {
        try {
            HWND hTrayNow = FindWindowW(L"Shell_TrayWnd", nullptr);
            DWORD curTrayPid = 0;
            if (hTrayNow) GetWindowThreadProcessId(hTrayNow, &curTrayPid);
            if (curTrayPid != GetCurrentProcessId()) {
                // 当前进程已不是任务栏宿主（explorer 已重启），本地缓存全部作废，不再写共享内存
                for (auto* b : g_bars) { delete b; }
                g_bars.clear();
                g_appliedAtomic.store(false);
                return;
            }
            if (!shm->OpenExisting()) return;

            TMReserveShared* sh = shm->p;
            if (!sh) return;
            if (sh->magic != TM_SHARED_MAGIC || sh->version != TM_SHARED_VERSION) {
                for (auto* b : g_bars) {
                    if (b->applied) RunOnUiThread(b->hTray, SlotRestoreBarProc, b, 4000);
                }
                return;
            }

            std::vector<HWND> trays;
            CollectAllTrays(trays);

            // 清理已消失窗口对应的槽位（拔屏等场景）
            for (size_t i = 0; i < g_bars.size();) {
                BarState* b = g_bars[i];
                bool found = false;
                for (HWND h : trays) { if (h == b->hTray) { found = true; break; } }
                if (!found || !IsWindow(b->hTray)) {
                    g_bars.erase(g_bars.begin() + i);
                    delete b;
                } else {
                    ++i;
                }
            }

            InterlockedExchange(&sh->explorerPid, static_cast<LONG>(GetCurrentProcessId()));
            InterlockedIncrement(&sh->dllHeartbeat);

            // 解析主程序指定的 TM 目标任务栏句柄
            LONG lo = InterlockedCompareExchange(&sh->taskbarHwndLo, 0, 0);
            LONG hi = InterlockedCompareExchange(&sh->taskbarHwndHi, 0, 0);
            ULONG_PTR hVal = (static_cast<ULONG_PTR>(static_cast<unsigned long>(hi)) << 32) | static_cast<unsigned long>(lo);
            HWND hTargetTray = reinterpret_cast<HWND>(hVal);
            auto isExplorerTrayWnd = [&](HWND h) -> bool {
                if (!h || !IsWindow(h)) return false;
                for (HWND t : trays) { if (t == h) return true; }
                return false;
            };
            if (!isExplorerTrayWnd(hTargetTray)) hTargetTray = hTrayNow;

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

            RECT rcTargetTray{};
            if (hTargetTray) GetWindowRect(hTargetTray, &rcTargetTray);
            bool posSane = hTargetTray && (tmLeftPx > rcTargetTray.left + 50 && tmLeftPx < rcTargetTray.right - reqWidth + 40);
            bool wantEnable = (enabled == 1 && tmAlive && reqWidth >= 40 && reqWidth < 3000 && posSane);

            if (!wantEnable) {
                bool anyRestored = false;
                for (auto* b : g_bars) {
                    if (b->applied || b->hasBaseline) {
                        RunOnUiThread(b->hTray, SlotRestoreBarProc, b, 4000);
                        anyRestored = true;
                    }
                    b->applied = false;
                }
                (void)anyRestored;
                g_appliedAtomic.store(false);
                InterlockedExchange(&sh->dllStatus, 3);
                return;
            }

            ULONGLONG nowTick = GetTickCount64();
            bool anyApplied = false;
            bool tmBarApplied = false;

            // 同时遍历并保护每一块屏幕的任务栏（切屏时不再还原另一块屏，杜绝跨屏压图标/压日期）
            for (HWND hTray : trays) {
                BarState* bar = nullptr;
                for (auto* b : g_bars) { if (b->hTray == hTray) { bar = b; break; } }
                if (!bar) {
                    bar = new BarState();
                    bar->hTray = hTray;
                    g_bars.push_back(bar);
                }

                RECT rcTray{};
                if (!GetWindowRect(hTray, &rcTray)) continue;
                double scale = static_cast<double>(GetDpiForWindow(hTray)) / 96.0;
                if (scale <= 0.1) scale = 2.0;

                // 周期性缓存各屏托盘/时钟最左元素位置（使切屏瞬间缓存即为热数据）
                if (bar->cachedSysLeftPx <= 0.0 || nowTick - bar->sysLeftTick > 2000) {
                    double q = QueryTraySystemLeftPx(hTray);
                    if (q > 0.0) bar->cachedSysLeftPx = q;
                    bar->sysLeftTick = nowTick;
                }

                bool isTmBar = (hTray == hTargetTray);
                double targetRightPx = 0.0;
                if (isTmBar) {
                    targetRightPx = static_cast<double>(tmLeftPx) - 12.0;
                } else {
                    double sysL = bar->cachedSysLeftPx > 0.0 ? bar->cachedSysLeftPx : (static_cast<double>(rcTray.right) - 469.0 * scale);
                    targetRightPx = sysL - 12.0;
                }

                if (!bar->rep || !bar->frame) {
                    if (nowTick - bar->lastLocateTryTick > 2000) {
                        bar->lastLocateTryTick = nowTick;
                        LocateMainFrameForTray(hTray, bar);
                    }
                    if (!bar->rep || !bar->frame) {
                        continue; // 该屏暂未定位到，不影响另一块屏继续保护
                    }
                }

                BarApplyParam ap;
                ap.bar = bar;
                ap.isTmBar = isTmBar;
                ap.targetRightPx = targetRightPx;
                ap.scale = scale;
                bool ran = RunOnUiThread(hTray, SlotApplyBarProc, &ap, 5000);
                if (ran && ap.ok) {
                    anyApplied = true;
                    if (isTmBar) {
                        tmBarApplied = true;
                        InterlockedExchange(&sh->slotLeftScreen, ap.maxBtnRightPx);
                        InterlockedExchange(&sh->slotTrayLeft, ap.trayLeftScreenPx);
                    }
                } else if (ap.frameDead) {
                    ReleaseBarBindingsOnly(bar);
                    bar->lastLocateTryTick = 0;
                }
            }

            g_appliedAtomic.store(anyApplied);
            InterlockedExchange(&sh->dllStatus, (tmBarApplied || anyApplied) ? 2 : 4);
        } catch (...) {}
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
