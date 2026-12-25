// TMTaskbarReserve.cpp
// 随 TrafficMonitor 同目录分发的 Windows 11 任务栏原生最小干预槽位预留模块（TAP 提供程序）。
//
// 加载方式（本次重构）：
//   - 由外部进程（TrafficMonitor.exe）直接调用系统导出 InitializeXamlDiagnosticsEx 将本 DLL 作为 TAP 加载进 explorer；
//     本 DLL 不再使用 CreateRemoteThread 自加载、不在 DllMain 内自起注入线程，也不自调 InitializeXamlDiagnosticsEx。
//     系统通过 DllGetClassObject -> IObjectWithSite::SetSite(IXamlDiagnostics*) 激活并启动工作线程。
//
// 设计原则（未占满零属性干预 + 满溢充分利用左侧空间的原生双态自适应）：
//   1. 永远不修改 TaskbarFrameRepeater 的 HorizontalAlignment，永远不修改单个 Taskbar.TaskListButton 的 MaxWidth。
//   2. 永远不修改外层 Taskbar.TaskbarFrame 及其背景容器（磨砂背景全宽连续无断层）。
//   3. 双态排布策略（作用于按钮行容器 TaskbarFrameRepeater，不触碰任何单按钮宽度与对齐）：
//      - 【纯原生居中态（默认）】：rep 的 Margin 与 MaxWidth 均保持 ClearValue（原生初始状态），
//        只要按钮群右边缘未逼近保护红线，其他按钮位置与宽度与退出 TM 完全一致（ΔX=0, ΔW=0）。
//      - 【单边预留态（右边缘逼近红线时切入）】：只施加单边 Margin（右保护时仅 Margin.Right 内移，左保护时仅 Margin.Left 内移），
//        MaxWidth 保持放开（ClearValue）；容器左边界保持 x=0 不被焊死：
//          · 过渡区（未触发原生紧凑）：原生以略偏中的中心自然排布全词标签，右边界不越过保护红线；
//          · 重度拥挤（触发原生紧凑）：原生紧凑模式自动左贴 x=0 并铺满至保护红线内边界，左侧空间 100% 利用，减少截字。
//      - 状态回退带大迟滞回差（进入线与退出线相差百余像素）且确认原生已退出紧凑铺满态后才 ClearValue(Margin) 还原，
//        临界点不来回跳变；所有位置与宽度变化均交由 Windows 原生排布器一次性动画完成，稳态不写值、无外部蠕动闭环。
//   4. 常数统一按 DIP 定义（像素值 = DIP * scale，scale = DPI / 96.0），支持左对齐分支与多 DPI 屏幕。
//   5. 线程与消息调度（消除超时 UAF、稳态零轮询）：
//      - 执行通过绑定在各任务栏 UI 线程上的【常驻隐藏消息窗口（HWND_MESSAGE）】以 PostMessage 异步消息派发；
//      - 所有跨线程任务均为【堆分配 + std::shared_ptr 自持生命周期】对象，任务参数绝不悬空；
//      - 触发时机：【输入参数变化立即投递】 + 【rep LayoutUpdated 布局更新事件驱动（60ms 最小间隔合并去抖）】 + 【1 秒低频兜底自检】；
//        LayoutUpdated 回调仅通过弱引用保活并投递消息，绝不直接重入修改 XAML 属性，注销由 RestoreTask 在 UI 线程完成。
//   6. 关闭任务栏窗口、关闭 win11_slot_reserve 或 TM 退出：异步投递 Restore 注销事件并 ClearValue 全部本地值，恢复纯原生。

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

#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;

namespace {
    const CLSID CLSID_TMReserveTap =
        {0xb4e29a10, 0x6f3c, 0x4a5d, {0x9e, 0x12, 0x3c, 0x7a, 0x8b, 0x9d, 0x0e, 0x5f}};

    const LONG TM_SHARED_MAGIC = 0x54524D53;
    const LONG TM_SHARED_VERSION = 5;

    // ---------------- 统一 DPI 缩放常数（全部以 DIP 为基准，像素值 = DIP * scale，scale = DPI / 96.0） ----------------
    constexpr double kGapDip = 6.0;               // 保护红线与 TM / 托盘的安全间距（DIP）：200% 缩放 = 12px
    constexpr double kSysTrayFallbackDip = 469.0;          // 主屏系统托盘区兜底宽（DIP）
    constexpr double kSecondaryTrayFallbackDip = 120.0;    // 副屏任务栏托盘/时钟兜底宽（DIP）：副屏托盘一般明显窄于主屏，避免兜底过大误压按钮
    constexpr double kNonCompactMinLeftDip = 60.0;         // 退出紧凑确认下限（DIP）：紧凑左贴时应用按钮距容器左边缘约 33~45 DIP，取 60 DIP 既可靠区分紧凑态，又兼容窄屏/多固定图标/左对齐
    constexpr double kSysExtraDip = 57.5;         // 原生排布器内部右侧系统预留附加量（DIP）：trayZone + 该值 = 紧凑模式内部右边界扣除量 R_true
    constexpr double kMinSysZoneDip = 100.0;      // R_true 下限（DIP）
    constexpr double kEnterSlackDip = 3.0;        // 切入单边预留态触发余量（DIP）：右边缘距保护红线仅余约 6px（200% 缩放）时切入
    constexpr double kExitHystDip = 90.0;         // 切回纯原生居中态迟滞带宽（DIP）：需退至保护红线内 180px（200% 缩放）以外才还原，彻底防振荡
    constexpr ULONGLONG kEventThrottleMs = 60;    // LayoutUpdated 事件投递最小间隔（毫秒）：动画过程平滑跟随且合并高频通知
    constexpr ULONGLONG kSteadyCheckMs = 1000;    // 稳态低频自检周期（毫秒），输入参数变化时无需等待该周期立即投递
    constexpr DWORD kWorkerLoopSleepMs = 150;     // 工作线程轻量唤醒周期（仅读共享内存整数与句柄状态，不碰 UI 线程）

#pragma pack(push, 4)
    struct TMReserveShared {
        volatile LONG magic;
        volatile LONG version;
        volatile LONG explorerPid;
        volatile LONG dllHeartbeat;
        volatile LONG dllStatus;         // 0=初始化 1=待命 2=预留生效中 3=已还原/停用 4=定位或重试中
        volatile LONG slotLeftScreen;    // 诊断输出：当前保护目标边界屏幕 X
        volatile LONG slotTrayLeft;      // 诊断输出：系统托盘左边缘屏幕像素
        volatile LONG tmLeftPx;          // 主程序写入：TM 窗口屏幕绝对左边缘 X（像素）
        volatile LONG tmTopPx;           // 主程序写入：TM 窗口屏幕绝对上边缘 Y（像素）

        volatile LONG tmPid;             // 主程序写入：主进程 PID
        volatile LONG enabled;           // 主程序写入：1=请求开启 0=请求关闭
        volatile LONG reserveWidthPx;    // 主程序写入：TM 窗口宽度（像素）
        volatile LONG tmHeartbeat;       // 主程序写入：主程序心跳
        volatile LONG taskbarHwndLo;     // 主程序写入：目标任务栏窗口句柄低 32 位
        volatile LONG taskbarHwndHi;     // 主程序写入：目标任务栏窗口句柄高 32 位
        volatile LONG slotSide;          // 主程序写入：0 = TM 在右侧（默认），1 = TM 在左侧（左对齐分支）

    };
#pragma pack(pop)

    static HMODULE g_hModule = nullptr;
    static com_ptr<IXamlDiagnostics> g_diag = nullptr;
    static std::atomic<int> g_restoreOutstanding{0};

    // RAII 内核句柄封装，配合 shared_ptr 跨线程安全共享生命周期（杜绝提前 CloseHandle 与句柄值复用）
    struct HandleHolder {
        HANDLE h = nullptr;
        explicit HandleHolder(HANDLE v) : h(v) {}
        ~HandleHolder() { if (h) CloseHandle(h); }
        HandleHolder(const HandleHolder&) = delete;
        HandleHolder& operator=(const HandleHolder&) = delete;
    };
    using SharedHandle = std::shared_ptr<HandleHolder>;

    static SharedHandle NewEventHandle() {
        HANDLE h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        return std::make_shared<HandleHolder>(h);
    }

    struct SharedMemClient {
        HANDLE hMap = nullptr;
        TMReserveShared* p = nullptr;

        bool OpenExisting() {
            if (p) return true;
            DWORD sid = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &sid);
            std::wstring name = L"Local\\TMReserveShared_v5_S" + std::to_wstring(sid);
            // 仅需读写权限，配合外部 SECURITY_ATTRIBUTES（DACL 含 Everyone + Medium IL 标签），兼容 Medium/High IL
            hMap = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
            if (!hMap) return false;
            p = reinterpret_cast<TMReserveShared*>(MapViewOfFile(hMap, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(TMReserveShared)));
            if (!p) { CloseHandle(hMap); hMap = nullptr; return false; }
            return true;
        }
        ~SharedMemClient() {
            if (p) UnmapViewOfFile(p);
            if (hMap) CloseHandle(hMap);
        }
    };

    // ---------------- 异步任务基类（堆分配，shared_ptr 自持生命周期，彻底消除 UAF） ----------------
    struct ITask {
        virtual ~ITask() = default;
        virtual void Run() = 0;
    };

    // 独立 SEH 包装函数：内部不含需要析构的 C++ 局部对象，避免编译器 C2712
    static void RunTaskSeh(ITask* t) {
        __try {
            t->Run();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }

    // ---------------- 常驻隐藏消息窗口派发通道（稳态主力，无钩子、无 SendMessageTimeout） ----------------
    static const wchar_t kAsyncWndClass[] = L"TMReserveAsyncMsgWnd_V4";
    static const UINT WM_TM_RUN_TASK = WM_APP + 0x4A7;

    struct AsyncEntry {
        HWND hWnd = nullptr;
        ULONGLONG postTick = 0;
        std::shared_ptr<ITask> task;
    };
    static std::mutex g_asyncMtx;
    static std::map<ULONG_PTR, AsyncEntry> g_asyncTasks;
    static std::atomic<ULONG_PTR> g_nextAsyncToken{1};

    static LRESULT CALLBACK AsyncWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_TM_RUN_TASK) {
            std::shared_ptr<ITask> task;
            {
                std::lock_guard<std::mutex> lk(g_asyncMtx);
                auto it = g_asyncTasks.find(static_cast<ULONG_PTR>(lParam));
                if (it != g_asyncTasks.end()) {
                    task = std::move(it->second.task);
                    g_asyncTasks.erase(it);
                }
            }
            if (task) {
                RunTaskSeh(task.get());   // 执行期间 task（局部 shared_ptr）保活，Run() 完成后自动释放参数
            }
            return 0;
        }
        if (msg == WM_NCDESTROY) {
            {
                std::lock_guard<std::mutex> lk(g_asyncMtx);
                for (auto it = g_asyncTasks.begin(); it != g_asyncTasks.end();) {
                    if (it->second.hWnd == hWnd) it = g_asyncTasks.erase(it);
                    else ++it;
                }
            }
            // 若该消息窗口被外部销毁且仍有任务没来得及执行，通知上层必要时重绑
            return DefWindowProcW(hWnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    static bool EnsureAsyncWndClassRegistered() {
        static bool s_registered = false;
        if (s_registered) return true;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = AsyncWndProc;
        wc.hInstance = g_hModule;
        wc.lpszClassName = kAsyncWndClass;
        ATOM atom = RegisterClassExW(&wc);
        if (atom) { s_registered = true; return true; }
        if (GetLastError() == ERROR_CLASS_ALREADY_EXISTS) { s_registered = true; return true; }
        return false;
    }

    // 必须在目标 UI 线程上下文内调用：创建属于该线程的常驻消息专用窗口
    static HWND CreateAsyncMsgWndOnCurrentThread() {
        if (!EnsureAsyncWndClassRegistered()) return nullptr;
        HWND h = CreateWindowExW(0, kAsyncWndClass, L"TMReserveAsync", WS_POPUP,
            0, 0, 0, 0, HWND_MESSAGE, nullptr, g_hModule, nullptr);
        return h;
    }

    static bool PostTaskAsync(HWND hMsgWnd, const std::shared_ptr<ITask>& task) {
        if (!hMsgWnd || !IsWindow(hMsgWnd) || !task) return false;
        ULONG_PTR token = g_nextAsyncToken.fetch_add(1);
        {
            std::lock_guard<std::mutex> lk(g_asyncMtx);
            // 保险丝：清理极端情况下超过 60 秒未被消费且窗口已失效的残留项
            ULONGLONG nowT = GetTickCount64();
            for (auto it = g_asyncTasks.begin(); it != g_asyncTasks.end();) {
                bool stale = (nowT - it->second.postTick > 60000) || !IsWindow(it->second.hWnd);
                if (stale) it = g_asyncTasks.erase(it);
                else ++it;
            }
            g_asyncTasks[token] = AsyncEntry{ hMsgWnd, nowT, task };
        }
        if (!PostMessageW(hMsgWnd, WM_TM_RUN_TASK, 0, static_cast<LPARAM>(token))) {
            std::lock_guard<std::mutex> lk(g_asyncMtx);
            g_asyncTasks.erase(token);
            return false;
        }
        return true;
    }

    // ---------------- 一次性安全引导通道（仅用于创建消息窗口与定位绑定，非常驻） ----------------
    static const UINT WM_TM_RUN_BOOT = WM_APP + 0x4B9;

    struct BootItem {
        std::function<void()> fn;
        SharedHandle done;
        HANDLE rawDone = nullptr;   // 指向 done->h（done 为 shared_ptr 保活，rawDone 永不悬空）
    };

    static void InvokeBootFnCppSafe(BootItem* bi) {
        try { if (bi && bi->fn) bi->fn(); } catch (...) {}
    }

    static void RunBootItemSeh(BootItem* bi) {
        __try {
            InvokeBootFnCppSafe(bi);
            if (bi && bi->rawDone) SetEvent(bi->rawDone);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (bi && bi->rawDone) SetEvent(bi->rawDone);
        }
    }

    static std::mutex g_bootMtx;
    static std::map<ULONG_PTR, std::shared_ptr<BootItem>> g_bootItems;
    static std::atomic<ULONG_PTR> g_nextBootToken{1};

    static LRESULT CALLBACK BootHookProc(int code, WPARAM wParam, LPARAM lParam) {
        if (code == HC_ACTION) {
            const CWPSTRUCT* cs = reinterpret_cast<const CWPSTRUCT*>(lParam);
            if (cs && cs->message == WM_TM_RUN_BOOT) {
                ULONG_PTR token = static_cast<ULONG_PTR>(cs->lParam);
                std::shared_ptr<BootItem> bi;
                {
                    std::lock_guard<std::mutex> lk(g_bootMtx);
                    auto it = g_bootItems.find(token);
                    if (it != g_bootItems.end()) {
                        bi = it->second;
                        g_bootItems.erase(it);
                    }
                }
                if (bi) {
                    // bi 为局部 shared_ptr：即便发送方超时返回，bi->fn 捕获的上下文与 done 事件句柄也必定存活到执行完
                    RunBootItemSeh(bi.get());
                }
            }
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    // 同步引导执行：只有当任务已完成（done 被置位）才返回 true；超时返回 false 后，调用方【严禁读取结果字段】。
    // userFn 内部只允许按值捕获 POD 指针或 std::shared_ptr 上下文，严禁按引用捕获调用方栈变量。
    static bool RunBootSync(HWND hwnd, const std::function<void()>& userFn, DWORD timeoutMs) {
        if (!hwnd || !IsWindow(hwnd)) return false;
        DWORD threadId = GetWindowThreadProcessId(hwnd, nullptr);
        if (!threadId) return false;

        if (threadId == GetCurrentThreadId()) {
            auto bi = std::make_shared<BootItem>();
            bi->done = NewEventHandle();
            bi->rawDone = bi->done ? bi->done->h : nullptr;
            bi->fn = userFn;
            RunBootItemSeh(bi.get());
            return true;
        }

        SharedHandle ev = NewEventHandle();
        if (!ev || !ev->h) return false;

        ULONG_PTR token = g_nextBootToken.fetch_add(1);
        auto bi = std::make_shared<BootItem>();
        bi->fn = userFn;
        bi->done = ev;
        bi->rawDone = ev->h;

        {
            std::lock_guard<std::mutex> lk(g_bootMtx);
            g_bootItems[token] = bi;
        }

        HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, BootHookProc, g_hModule, threadId);
        if (!hook) {
            std::lock_guard<std::mutex> lk(g_bootMtx);
            g_bootItems.erase(token);
            return false;
        }

        ULONGLONG startTick = GetTickCount64();
        DWORD_PTR msgResult = 0;
        BOOL sent = SendMessageTimeoutW(hwnd, WM_TM_RUN_BOOT, 0, static_cast<LPARAM>(token),
            SMTO_ABORTIFHUNG, timeoutMs, &msgResult);
        UnhookWindowsHookEx(hook);

        if (!sent) {
            std::lock_guard<std::mutex> lk(g_bootMtx);
            g_bootItems.erase(token);
            return false;
        }

        ULONGLONG elapsed = GetTickCount64() - startTick;
        DWORD remain = (elapsed >= timeoutMs) ? 0 : static_cast<DWORD>(timeoutMs - elapsed);
        DWORD wr = WaitForSingleObject(ev->h, remain);
        if (wr == WAIT_OBJECT_0) {
            // 确认 userFn 已执行完毕，结果可安全读取
            return true;
        }
        // 超时：清理 map 中尚未被取走的项（若已被钩子取出执行，则由钩子栈上的 shared_ptr 继续保活直至完成）
        {
            std::lock_guard<std::mutex> lk(g_bootMtx);
            g_bootItems.erase(token);
        }
        return false;
    }

    // ---------------- 视觉树辅助（仅在绑定定位或首次 Clean / 还原时使用，稳态绝不遍历） ----------------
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
        if (cn == L"Taskbar.TaskListButtonPanel") return;

        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return; }
        for (int i = 0; i < n && i < 50; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch) CollectAppButtons(ch, out, depth + 1, onlyVisible);
            } catch (...) {}
        }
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

    static double GetScaleForHwnd(HWND hWnd) {
        UINT dpi = hWnd ? GetDpiForWindow(hWnd) : 0;
        if (dpi == 0) dpi = GetDpiForSystem();
        if (dpi == 0) dpi = 96;
        double s = static_cast<double>(dpi) / 96.0;
        return s > 0.1 ? s : 1.0;
    }

    static double DMax(double a, double b) { return (a > b) ? a : b; }
    static double DMin(double a, double b) { return (a < b) ? a : b; }

    // ---------------- 视觉树快照（修复版：参数与回调全部由 shared_ptr/com_ptr 强引用保活） ----------------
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
        com_ptr<Watcher> watcher;                 // 强引用 Watcher（IVisualTreeServiceCallback2* 公有继承自 IVisualTreeServiceCallback*），即便超时也不产生悬空回调
        SharedHandle done;
        HRESULT hr = E_FAIL;
        bool isAdvise = true;
    };

    static DWORD WINAPI AdviseCallThread(LPVOID p) {
        // 子线程独立持有一份 shared_ptr：主线程超时直接返回也不影响这里的 diag / cb / done 存活
        std::shared_ptr<AdviseParam> ap = *static_cast<std::shared_ptr<AdviseParam>*>(p);
        delete static_cast<std::shared_ptr<AdviseParam>*>(p);

        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool coOk = (hrCo == S_OK || hrCo == S_FALSE);
        try {
            auto service = ap->diag.as<IVisualTreeService3>();
            if (ap->isAdvise) ap->hr = service->AdviseVisualTreeChange(ap->watcher.get());
            else { service->UnadviseVisualTreeChange(ap->watcher.get()); ap->hr = S_OK; }
        } catch (...) { ap->hr = E_FAIL; }

        HANDLE hEv = ap->done ? ap->done->h : nullptr;
        if (coOk) CoUninitialize();
        // 最后再 SetEvent，唤醒前本函数不再访问 ap 的任何字段（仅 apLocal 析构安全执行）
        if (hEv) SetEvent(hEv);
        return 0;
    }

    static bool RunAdviseCall(com_ptr<IXamlDiagnostics> diag, const com_ptr<Watcher>& watcher, bool isAdvise) {
        if (!diag || !watcher) return false;
        auto ap = std::make_shared<AdviseParam>();
        ap->diag = diag;
        ap->watcher = watcher;
        ap->isAdvise = isAdvise;
        ap->done = NewEventHandle();
        if (!ap->done || !ap->done->h) return false;

        auto* arg = new std::shared_ptr<AdviseParam>(ap);
        HANDLE h = CreateThread(nullptr, 0, AdviseCallThread, arg, 0, nullptr);
        if (!h) { delete arg; return false; }
        DWORD wr = WaitForSingleObject(ap->done->h, 12000);
        CloseHandle(h);
        // 超时直接返回 false：ap 与 cb 由子线程栈上的 apLocal 保活到线程结束，无任何句柄提前关闭或对象提前析构
        return (wr == WAIT_OBJECT_0);
    }

    // ---------------- 任务栏绑定状态（shared_ptr 管理；原子状态跨线程安全，非原子字段只在指定线程访问） ----------------
    struct BarState {
        HWND hTray = nullptr;
        HWND hMsgWnd = nullptr;                          // 仅 worker 线程读写（常驻消息窗口句柄）

        // frame / rep 指针本身仅由 worker 线程读写（任务通过构造时拷贝 shared_ptr 获得自己的引用）
        std::shared_ptr<FrameworkElement> frame;
        std::shared_ptr<FrameworkElement> rep;

        // 跨 worker / UI 线程共享的原子标志
        std::atomic<bool> applied{false};
        std::atomic<bool> cleanedNativeOnce{false};
        std::atomic<bool> frameDead{false};
        std::atomic<bool> applyInFlight{false};
        std::atomic<bool> restoreInFlight{false};           // RestoreTask 在途标记（防 worker 每 150ms 重复入队）
        std::atomic<ULONGLONG> restorePostTick{0};          // RestoreTask 投递时间戳（10 秒超时自愈重试）
        std::atomic<bool> frameResetInFlight{false};        // frameDead 后等待 UI 线程注销旧事件期间禁止重定位

        // 应用按钮左右边界缓存：由 worker 后台线程查 UIA 后原子写入，UI 线程仅原子读取（UI 线程零 UIA 调用）
        std::atomic<double> evMinAppLeftPx{0.0};
        std::atomic<double> evMaxAppRightPx{0.0};
        std::atomic<bool> evBoundsValid{false};

        // 仅由 UI 线程任务内读写（worker 绝不读写该字段）
        double lastAppliedMaxWDip = -1.0;           // 兼容保留字段
        bool useMarginReserve = false;              // 双态状态：false=纯原生居中态(ClearValue)，true=单边 Margin 预留态
        Thickness origMargin{0, 0, 0, 0};           // 首次 ClearValue 后的原生 Margin
        double lastAppliedMarginRightDip = -1.0;    // 单边预留态幂等缓存（-1 表示当前为纯原生 ClearValue）
        double lastAppliedMarginLeftDip = -1.0;
        std::shared_ptr<FrameworkElement> evFrame;  // 仅 UI 线程读写的事件回调保活引用（worker 不碰）
        std::shared_ptr<FrameworkElement> evRep;    // 仅 UI 线程读写的事件回调保活引用（worker 不碰）
        winrt::event_token layoutUpdatedToken{};    // LayoutUpdated 订阅句柄（UI 线程注册/注销）
        std::atomic<bool> eventHookActive{false};   // 事件订阅是否有效（跨线程只读检查）
        std::atomic<ULONGLONG> lastEventPostTick{0};// 事件投递限流时间戳（原子跨线程安全）
        std::atomic<ULONG_PTR> hMsgWndAtomic{0};    // 消息窗口句柄的原子镜像（供非 worker 线程安全读取）

        // 供 LayoutUpdated 回调（非 worker 线程）安全读取的最新目标参数（由 worker 原子写入）
        std::atomic<double> evTargetPx{0.0};
        std::atomic<double> evSysLeftPx{0.0};
        std::atomic<double> evScale{1.0};
        std::atomic<int> evMode{0};

        // 仅 worker 线程读写的调度缓存
        double cachedSysLeftPx = 0.0;
        ULONGLONG sysLeftTick = 0;
        ULONGLONG lastLocateTryTick = 0;
        ULONGLONG lastPostApplyTick = 0;
        ULONGLONG lastMsgWndTryTick = 0;
        bool lastPostedValid = false;
        double lastPostedTargetPx = 0.0;
        double lastPostedScale = 0.0;
        double lastPostedSysLeftPx = 0.0;
        double lastQueriedMinLeft = 0.0;                    // 仅 worker 读写：上次 UIA 查询到的应用按钮左/右边界（用于变化主动触发）
        double lastQueriedMaxRight = 0.0;
        bool hasQueriedBoundsOnce = false;                  // 仅 worker 读写
        RECT lastPostedTrayRect{};
        LONG lastPostedMode = -1;
        bool lastPostedIsTm = false;
    };

    static std::vector<std::shared_ptr<BarState>> g_bars;   // 仅 worker 线程访问

    // 定位绑定上下文（堆分配，shared_ptr 管理，引导任务按值捕获 shared_ptr）
    struct LocateCtx {
        com_ptr<IXamlDiagnostics> diag;
        std::shared_ptr<TreeSnapshot> snap;
        double scale = 1.0;
        double trayWinWidthPx = 0.0;
        std::wstring probePrefix;
        std::vector<std::shared_ptr<FrameworkElement>> cands;
        std::vector<std::wstring> origNames;
        std::vector<std::wstring> probeNames;
        int matchedIndex = -1;
        bool bound = false;
        std::shared_ptr<FrameworkElement> outFrame;
        std::shared_ptr<FrameworkElement> outRep;
    };

    static void CollectCandidatesImpl(const std::shared_ptr<LocateCtx>& lp) {
        if (!lp) return;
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
                    for (int i = 0; i < nc && i < 60; ++i) {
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

    static void RestoreNamesImpl(const std::shared_ptr<LocateCtx>& lp) {
        if (!lp) return;
        for (size_t i = 0; i < lp->cands.size(); ++i) {
            try {
                if (lp->cands[i] && *lp->cands[i]) {
                    const wchar_t* rn = (i < lp->origNames.size() && !lp->origNames[i].empty()) ? lp->origNames[i].c_str() : L"TaskbarFrame";
                    (*lp->cands[i]).Name(rn);
                }
            } catch (...) {}
        }
    }

    static void BindChosenImpl(const std::shared_ptr<LocateCtx>& lp) {
        if (!lp) return;
        try {
            if (lp->matchedIndex >= 0 && lp->matchedIndex < static_cast<int>(lp->cands.size())) {
                auto cand = lp->cands[lp->matchedIndex];
                if (!cand || !*cand) return;
                FrameworkElement frame = *cand;
                if (!MatchMainFrame(frame, lp->trayWinWidthPx, lp->scale)) return;
                FrameworkElement rep = FindByName(frame, L"TaskbarFrameRepeater", 0, 6);
                if (!rep) FindRepeaterFallback(frame, rep, 0);
                if (!rep) return;
                lp->outFrame = std::make_shared<FrameworkElement>(frame);
                lp->outRep = std::make_shared<FrameworkElement>(rep);
                lp->bound = true;
            }
        } catch (...) { lp->bound = false; }
    }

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

    static void SetDiag(volatile LONG* field, LONG val) {
        if (field) InterlockedExchange(field, val);
    }

    static bool LocateMainFrameForTray(HWND hTray, const std::shared_ptr<BarState>& bar) {
        if (!bar || !hTray || !g_diag) {
            return false;
        }
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return false;
        double scale = GetScaleForHwnd(hTray);

        auto ctx = std::make_shared<LocateCtx>();
        ctx->diag = g_diag;
        ctx->snap = std::make_shared<TreeSnapshot>();
        ctx->scale = scale;
        ctx->trayWinWidthPx = static_cast<double>(rcTray.right - rcTray.left);
        ctx->probePrefix = L"TMResProbe_" + std::to_wstring(GetTickCount()) + L"_" + std::to_wstring(reinterpret_cast<ULONG_PTR>(hTray) & 0xFFFF) + L"_";

        auto snap = ctx->snap;
        auto watcher = winrt::make_self<Watcher>(snap);
        bool adv1 = false, adv2 = false;
        if (watcher) {
            adv1 = RunAdviseCall(g_diag, watcher, true);
            adv2 = RunAdviseCall(g_diag, watcher, false);
        }

        bool colOk = RunBootSync(hTray, [ctx]() { CollectCandidatesImpl(ctx); }, 6000);
        if (!colOk || ctx->cands.empty()) {
            if (!ctx->cands.empty()) (void)RunBootSync(hTray, [ctx]() { RestoreNamesImpl(ctx); }, 3000);
            return false;
        }

        ctx->matchedIndex = FindCandidateIndexViaUia(hTray, ctx->probeNames);
        if (ctx->matchedIndex < 0 && ctx->cands.size() == 1) {
            HWND hMain = FindWindowW(L"Shell_TrayWnd", nullptr);
            if (hTray == hMain) ctx->matchedIndex = 0;
        }

        (void)RunBootSync(hTray, [ctx]() { RestoreNamesImpl(ctx); }, 3000);
        bool bindOk = false;
        if (ctx->matchedIndex >= 0) {
            bindOk = RunBootSync(hTray, [ctx]() { BindChosenImpl(ctx); }, 4000);
        }
        if (bindOk && ctx->bound && ctx->outFrame && ctx->outRep) {
            bar->frame = ctx->outFrame;
            bar->rep = ctx->outRep;
            bar->cleanedNativeOnce.store(false);
            bar->applied.store(false);
            bar->frameDead.store(false);
            bar->lastPostedValid = false;
            bar->lastPostApplyTick = 0;
            return true;
        }
        return false;
    }

    // ---------------- 稳态执行任务（常驻消息窗口异步派发 + LayoutUpdated 事件驱动，稳态零轮询） ----------------
    struct InFlightGuard {
        std::atomic<bool>& flag;
        explicit InFlightGuard(std::atomic<bool>& f) : flag(f) {}
        ~InFlightGuard() { flag.store(false); }
    };

    // 仅在 ReserveWorkerThread 后台线程调用（严禁在 Explorer 任务栏 UI 线程调用，避免同步 WM_GETOBJECT / COM 重入死锁）
    static bool QueryAppButtonsBounds(HWND hTray, double& outMinLeft, double& outMaxRight) {
        outMinLeft = 0.0; outMaxRight = 0.0;
        if (!hTray || !IsWindow(hTray)) return false;
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return false;

        static IUIAutomation* s_pBoundsUia = nullptr; // 仅 worker 单线程使用（与 QueryTraySystemLeftPx 相同模式）
        if (!s_pBoundsUia) {
            IUIAutomation* rawUia = nullptr;
            HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rawUia));
            if (FAILED(hr) || !rawUia) return false;
            s_pBoundsUia = rawUia;
        }

        IUIAutomationElement* pTrayEl = nullptr;
        IUIAutomationCondition* pCond = nullptr;
        IUIAutomationElementArray* pArr = nullptr;
        bool ok = false;
        VARIANT v;
        VariantInit(&v);
        try {
            if (SUCCEEDED(s_pBoundsUia->ElementFromHandle(hTray, &pTrayEl)) && pTrayEl) {
                v.vt = VT_BSTR;
                v.bstrVal = SysAllocString(L"Taskbar.TaskListButtonAutomationPeer");
                if (SUCCEEDED(s_pBoundsUia->CreatePropertyCondition(UIA_ClassNamePropertyId, v, &pCond)) && pCond &&
                    SUCCEEDED(pTrayEl->FindAll(TreeScope_Descendants, pCond, &pArr)) && pArr) {
                    int len = 0;
                    pArr->get_Length(&len);
                    double minL = 0.0, maxR = 0.0;
                    int cnt = 0;
                    for (int i = 0; i < len && i < 120; ++i) {
                        IUIAutomationElement* pEl = nullptr;
                        if (SUCCEEDED(pArr->GetElement(i, &pEl)) && pEl) {
                            RECT rc{};
                            if (SUCCEEDED(pEl->get_CurrentBoundingRectangle(&rc))) {
                                if (rc.right > rc.left && rc.bottom > rc.top && rc.top >= rcTray.top - 30 && rc.left >= rcTray.left - 30) {
                                    if (cnt == 0 || rc.left < minL) minL = static_cast<double>(rc.left);
                                    if (cnt == 0 || rc.right > maxR) maxR = static_cast<double>(rc.right);
                                    ++cnt;
                                }
                            }
                            pEl->Release();
                        }
                    }
                    if (cnt > 0) {
                        outMinLeft = minL; outMaxRight = maxR; ok = true;
                    } else {
                        // 完全没有应用按钮时视为占宽为 0（既不触发拥挤，也允许安全退回纯原生）
                        outMinLeft = static_cast<double>(rcTray.right);
                        outMaxRight = static_cast<double>(rcTray.left);
                        ok = true;
                    }
                }
            }
        } catch (...) { ok = false; }
        if (pArr) pArr->Release();
        if (pCond) pCond->Release();
        if (pTrayEl) pTrayEl->Release();
        VariantClear(&v);
        return ok;
    }

    static void EnsureLayoutEventHook(const std::shared_ptr<BarState>& bar, const FrameworkElement& rep);

    // mode: 0 = 右侧保护（TM 在右侧，或无 TM 屏保护本屏托盘），1 = 左侧保护（TM 停靠在任务栏左侧）
    static void ApplyFixedLayoutCore(const std::shared_ptr<BarState>& bar, const FrameworkElement& frame, const FrameworkElement& rep,
        double targetBoundaryPx, double sysLeftPx, double scale, int mode) {
        if (!bar || !rep) return;
        RECT rcTray{};
        if (!GetWindowRect(bar->hTray, &rcTray)) return;

        //   1. 首次绑定：ClearValue 还原纯原生并记录原生 Margin（仅一次，不遍历视觉树）
        if (!bar->cleanedNativeOnce.load()) {
            try { rep.ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
            try { rep.ClearValue(FrameworkElement::HorizontalAlignmentProperty()); } catch (...) {}
            try { rep.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
            std::vector<FrameworkElement> allBtns;
            try { CollectAppButtons(frame, allBtns, 0, false); } catch (...) {}
            for (auto& b : allBtns) {
                try { b.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
            }
            try { bar->origMargin = rep.Margin(); } catch (...) { bar->origMargin = Thickness{0, 0, 0, 0}; }
            bar->lastAppliedMarginRightDip = -1.0;
            bar->lastAppliedMarginLeftDip = -1.0;
            bar->useMarginReserve = false;
            bar->cleanedNativeOnce.store(true);
            EnsureLayoutEventHook(bar, rep);
        }

        //   2. 统一 DIP 缩放计算原生内部右侧系统预留量 R_true_px（主屏与副屏分开兜底宽，避免副屏误用主屏宽兜底）
        bool isPrimaryTray = (bar->hTray == FindWindowW(L"Shell_TrayWnd", nullptr));
        double fallbackTrayDip = isPrimaryTray ? kSysTrayFallbackDip : kSecondaryTrayFallbackDip;
        double sysLeftEff = (sysLeftPx > static_cast<double>(rcTray.left) + 50.0)
            ? sysLeftPx : (static_cast<double>(rcTray.right) - fallbackTrayDip * scale);
        double trayZoneW_px = DMax(0.0, static_cast<double>(rcTray.right) - sysLeftEff);
        double R_true_px = DMax(kMinSysZoneDip * scale, trayZoneW_px + kSysExtraDip * scale);

        // 只读 worker 后台线程查好的原子缓存，UI 线程绝不直接调用 UIA
        double minAppLeft = bar->evMinAppLeftPx.load();
        double maxAppRight = bar->evMaxAppRightPx.load();
        bool hasBounds = bar->evBoundsValid.load();

        //   3. 双态状态机迁移（带物理迟滞回差与紧凑态确认，避免临界点乒乓切换；边界缓存未就绪时保持当前态不盲动）
        double mRightTargetDip = bar->origMargin.Right;
        double mLeftTargetDip = bar->origMargin.Left;

        if (!hasBounds) {
            // 保持当前 bar->useMarginReserve 不变
        } else if (mode == 1) {
            // 左保护：左保护红线 targetBoundaryPx 为 TM 右边缘 + 间距；单边 Margin.Left 将紧凑左贴边界内移至红线处
            double mLeftAddPx = DMax(0.0, targetBoundaryPx - static_cast<double>(rcTray.left));
            mLeftTargetDip = bar->origMargin.Left + mLeftAddPx / scale;
            if (!bar->useMarginReserve) {
                if (hasBounds && minAppLeft <= targetBoundaryPx + kEnterSlackDip * scale) {
                    bar->useMarginReserve = true;
                }
            } else {
                bool notCompactSpread = hasBounds && (maxAppRight < static_cast<double>(rcTray.right) - R_true_px - 20.0 * scale);
                if (hasBounds && notCompactSpread && minAppLeft > targetBoundaryPx + kExitHystDip * scale) {
                    bar->useMarginReserve = false;
                }
            }
        } else {
            // 右侧保护（默认，含无 TM 屏保护本屏托盘）：红线 targetBoundaryPx 为保护左边界
            double mRightAddPx = DMax(0.0, (static_cast<double>(rcTray.right) - R_true_px) - targetBoundaryPx);
            mRightTargetDip = bar->origMargin.Right + mRightAddPx / scale;
            if (!bar->useMarginReserve) {
                if (hasBounds && maxAppRight >= targetBoundaryPx - kEnterSlackDip * scale) {
                    bar->useMarginReserve = true;
                }
            } else {
                // 紧凑左贴时应用按钮距容器左边缘仅约 33~45 DIP，取 60 DIP 即可区分紧凑态，避免窄屏/多固定图标卡死在 200 DIP 阈值上
                double minLeftNotCompactPx = static_cast<double>(rcTray.left) + kNonCompactMinLeftDip * scale;
                bool notCompactSpread = (minAppLeft > minLeftNotCompactPx);
                if (notCompactSpread && maxAppRight < targetBoundaryPx - kExitHystDip * scale) {
                    bar->useMarginReserve = false;
                }
            }
        }

        //   4. 幂等写入：MaxWidth 永远保持 ClearValue；Margin 仅在状态或目标值变化时写一次，动画 100% 交给原生
        try {
            double curMaxW = rep.MaxWidth();
            if (!std::isinf(curMaxW)) {
                rep.ClearValue(FrameworkElement::MaxWidthProperty());
            }
        } catch (...) {}

        try {
            if (bar->useMarginReserve) {
                if (mode == 1) {
                    double curL = mLeftTargetDip;
                    try { curL = rep.Margin().Left; } catch (...) {}
                    if (bar->lastAppliedMarginLeftDip < 0.0 || std::abs(curL - mLeftTargetDip) > 0.25) {
                        rep.Margin(Thickness(mLeftTargetDip, bar->origMargin.Top, bar->origMargin.Right, bar->origMargin.Bottom));
                    }
                    bar->lastAppliedMarginLeftDip = mLeftTargetDip;
                } else {
                    double curR = mRightTargetDip;
                    try { curR = rep.Margin().Right; } catch (...) {}
                    if (bar->lastAppliedMarginRightDip < 0.0 || std::abs(curR - mRightTargetDip) > 0.25) {
                        rep.Margin(Thickness(bar->origMargin.Left, bar->origMargin.Top, mRightTargetDip, bar->origMargin.Bottom));
                    }
                    bar->lastAppliedMarginRightDip = mRightTargetDip;
                }
            } else {
                if (bar->lastAppliedMarginRightDip >= 0.0 || bar->lastAppliedMarginLeftDip >= 0.0) {
                    rep.ClearValue(FrameworkElement::MarginProperty());
                    bar->lastAppliedMarginRightDip = -1.0;
                    bar->lastAppliedMarginLeftDip = -1.0;
                }
            }
        } catch (...) {}

        bar->applied.store(true);
    }

    class ApplyTask : public ITask {
    public:
        std::shared_ptr<BarState> bar;
        std::shared_ptr<FrameworkElement> frame;
        std::shared_ptr<FrameworkElement> rep;
        double targetBoundaryPx = 0.0;
        double sysLeftPx = 0.0;
        double scale = 1.0;
        int mode = 0;

        ApplyTask(std::shared_ptr<BarState> b, std::shared_ptr<FrameworkElement> f, std::shared_ptr<FrameworkElement> r,
            double targetPx, double sysLeft, double sc, int m)
            : bar(std::move(b)), frame(std::move(f)), rep(std::move(r)), targetBoundaryPx(targetPx), sysLeftPx(sysLeft), scale(sc), mode(m) {}

        void Run() override {
            if (!bar) return;
            InFlightGuard guard(bar->applyInFlight);
            if (!frame || !rep) {
                bar->frameDead.store(true);
                return;
            }
            try {
                (void)frame->ActualWidth();
                (void)rep->ActualWidth();
            } catch (...) {
                bar->applied.store(false);
                bar->cleanedNativeOnce.store(false);
                bar->frameDead.store(true);
                return;
            }
            try {
                ApplyFixedLayoutCore(bar, *frame, *rep, targetBoundaryPx, sysLeftPx, scale, mode);
            } catch (...) {
                bar->applied.store(false);
                bar->frameDead.store(true);
            }
        }
    };

    // LayoutUpdated 事件回调：只在 UI 线程投递 PostMessage 异步任务，绝不直接改 XAML 属性；60ms 最小间隔合并去抖
    static void EnsureLayoutEventHook(const std::shared_ptr<BarState>& bar, const FrameworkElement& rep) {
        if (!bar || !rep || bar->eventHookActive.load()) return;
        try {
            std::weak_ptr<BarState> weakBar = bar;
            bar->evFrame = bar->frame;
            bar->evRep = bar->rep;
            auto handler = winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>(
                [weakBar](winrt::Windows::Foundation::IInspectable const&, winrt::Windows::Foundation::IInspectable const&) {
                    auto sb = weakBar.lock();
                    if (!sb || !sb->eventHookActive.load() || sb->applyInFlight.load()) return;
                    HWND hMsg = reinterpret_cast<HWND>(sb->hMsgWndAtomic.load());
                    if (!hMsg || !IsWindow(hMsg)) return;
                    if (!sb->evRep || !*(sb->evRep) || !sb->evFrame || !*(sb->evFrame)) return;

                    ULONGLONG nowT = GetTickCount64();
                    ULONGLONG lastT = sb->lastEventPostTick.load();
                    if (lastT != 0 && nowT - lastT < kEventThrottleMs) return;
                    if (!sb->lastEventPostTick.compare_exchange_strong(lastT, nowT)) return;

                    double tPx = sb->evTargetPx.load();
                    double sPx = sb->evSysLeftPx.load();
                    double sc = sb->evScale.load();
                    int md = sb->evMode.load();
                    if (tPx <= 0.0 || sc <= 0.0) return;

                    auto task = std::make_shared<ApplyTask>(sb, sb->evFrame, sb->evRep, tPx, sPx, sc, md);
                    sb->applyInFlight.store(true);
                    if (!PostTaskAsync(hMsg, task)) {
                        sb->applyInFlight.store(false);
                    }
                });
            bar->layoutUpdatedToken = rep.LayoutUpdated(handler);
            bar->eventHookActive.store(true);
        } catch (...) {
            bar->eventHookActive.store(false);
        }
    }

    // 仅在 UI 线程调用：注销当前 LayoutUpdated 订阅并清空事件保活与双态缓存（不依赖外部传入的 rep 是否非空）
    static void UnhookEventOnUiThread(const std::shared_ptr<BarState>& bar) {
        if (!bar) return;
        std::shared_ptr<FrameworkElement> localEvRep = bar->evRep; // 先抓住强引用保活，确保注销时对象未析构
        if (bar->eventHookActive.exchange(false)) {
            if (localEvRep && *localEvRep) {
                try { if (bar->layoutUpdatedToken.value != 0) (*localEvRep).LayoutUpdated(bar->layoutUpdatedToken); } catch (...) {}
            }
            bar->layoutUpdatedToken = winrt::event_token{};
        }
        bar->evFrame = nullptr;
        bar->evRep = nullptr;
        bar->useMarginReserve = false;
        bar->lastAppliedMarginRightDip = -1.0;
        bar->lastAppliedMarginLeftDip = -1.0;
    }

    // frameDead（XAML 树失效重建）专用：在 UI 线程注销旧订阅并清理旧 rep 本地值，完成后放行 worker 重新定位绑定
    class FrameResetTask : public ITask {
    public:
        std::shared_ptr<BarState> bar;
        std::shared_ptr<FrameworkElement> oldRep;
        std::atomic<bool> finished{false};

        FrameResetTask(std::shared_ptr<BarState> b, std::shared_ptr<FrameworkElement> r)
            : bar(std::move(b)), oldRep(std::move(r)) {}

        ~FrameResetTask() override {
            // 若任务因极端原因从未执行便被释放，也保证放行 worker 并复位 hook 标记（仅操作原子量与跨线程共享的原子标记）
            if (!finished.load()) {
                if (bar) {
                    bar->eventHookActive.store(false);
                    bar->frameResetInFlight.store(false);
                }
            }
        }

        void Run() override {
            bool expected = false;
            if (!finished.compare_exchange_strong(expected, true)) return;
            if (bar) {
                if (oldRep && *oldRep) {
                    try { (*oldRep).ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                    try { (*oldRep).ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                }
                UnhookEventOnUiThread(bar);
                bar->applied.store(false);
                bar->cleanedNativeOnce.store(false);
                bar->frameResetInFlight.store(false);
            }
        }
    };

    class RestoreTask : public ITask {
    public:
        std::shared_ptr<BarState> bar;
        std::shared_ptr<FrameworkElement> frame;
        std::shared_ptr<FrameworkElement> rep;
        std::atomic<bool> ran{false};        // 保证 XAML 属性清理与事件注销只执行一次
        std::atomic<bool> settled{false};    // 保证 restoreInFlight 复位与全局计数递减恰好一次（含析构兜底）

        // 修复：std::move(b) 后参数 b 已为空，必须判断成员 bar 才能拿到 frame / rep
        explicit RestoreTask(std::shared_ptr<BarState> b) : bar(std::move(b)) {
            if (bar) { frame = bar->frame; rep = bar->rep; }
        }

        ~RestoreTask() override { Settle(); }

        void Settle() {
            if (!settled.exchange(true)) {
                if (bar) {
                    bar->restoreInFlight.store(false);
                    bar->restorePostTick.store(0);
                }
                g_restoreOutstanding.fetch_sub(1);
            }
        }

        void Run() override {
            if (ran.exchange(true)) return; // 防重复执行
            try {
                // 先注销事件并清理 bar 内部状态（即使旧 rep 已失效也能正确清理状态字段与引用）
                UnhookEventOnUiThread(bar);
                if (rep && *rep) {
                    try { (*rep).ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                    try { (*rep).ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                    try { (*rep).ClearValue(FrameworkElement::HorizontalAlignmentProperty()); } catch (...) {}
                }
                std::vector<FrameworkElement> allBtns;
                if (frame && *frame) {
                    try { CollectAppButtons(*frame, allBtns, 0, false); } catch (...) {}
                }
                for (auto& el : allBtns) {
                    try { el.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                }
            } catch (...) {}
            if (bar) {
                bar->applied.store(false);
                bar->cleanedNativeOnce.store(false);
            }
            Settle(); // 所有清理与计数结算完成后才释放 restoreInFlight，外层据此把 dllStatus 置为 3
        }
    };

    // 投递 Restore：带 restoreInFlight 原子防重（避免 worker 每 150ms 重复入队）与 10 秒超时自愈
    static void DispatchRestore(const std::shared_ptr<BarState>& bar) {
        if (!bar) return;
        if (!bar->applied.load() && !bar->cleanedNativeOnce.load() && !bar->eventHookActive.load() && !bar->restoreInFlight.load()) return;

        ULONGLONG nowT = GetTickCount64();
        if (bar->restoreInFlight.load()) {
            ULONGLONG postT = bar->restorePostTick.load();
            if (postT != 0 && nowT - postT < 10000) return; // 已有在途任务，直接跳过
            // 超过 10 秒未完成视为异常，允许重新发起一次自愈恢复
        }
        bool expected = false;
        if (!bar->restoreInFlight.compare_exchange_strong(expected, true)) return;
        bar->restorePostTick.store(nowT);

        g_restoreOutstanding.fetch_add(1);
        auto task = std::make_shared<RestoreTask>(bar);
        bool posted = false;
        if (bar->hMsgWnd && IsWindow(bar->hMsgWnd)) {
            posted = PostTaskAsync(bar->hMsgWnd, task);
        }
        if (!posted) {
            if (bar->hTray && IsWindow(bar->hTray)) {
                (void)RunBootSync(bar->hTray, [task]() { task->Run(); }, 3000);
            } else {
                task->Run();
            }
        }
        // 若 RunBootSync 超时，task 由 shared_ptr 持有保活：稍后跑完则由 Run() 结算；若最终未跑而被释放，则由析构 Settle() 兜底结算
    }

    struct WorkerCtx {
        HANDLE hTmProc = nullptr;
        DWORD cachedTmPid = 0;
        LONG lastTmHb = -1;
        ULONGLONG lastTmHbTick = 0;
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
                v.lVal = 50000; // Button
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

    struct CreateWndResult {
        HWND hwnd = nullptr;
    };

    static bool EnsureBarMsgWindow(HWND hTray, const std::shared_ptr<BarState>& bar, ULONGLONG nowTick) {
        if (!bar) return false;
        if (bar->hMsgWnd && IsWindow(bar->hMsgWnd)) return true;
        bar->hMsgWnd = nullptr;
        bar->hMsgWndAtomic.store(0);
        if (nowTick - bar->lastMsgWndTryTick < 1000 && bar->lastMsgWndTryTick != 0) return false;
        bar->lastMsgWndTryTick = nowTick;

        auto res = std::make_shared<CreateWndResult>();
        // 结果写入 res（堆对象，shared_ptr 持有）；只有 RunBootSync 确认完成才读取 res->hwnd
        bool ok = RunBootSync(hTray, [res]() {
            res->hwnd = CreateAsyncMsgWndOnCurrentThread();
        }, 5000);
        if (ok && res->hwnd && IsWindow(res->hwnd)) {
            bar->hMsgWnd = res->hwnd;
            bar->hMsgWndAtomic.store(reinterpret_cast<ULONG_PTR>(res->hwnd));
            return true;
        }
        return false;
    }

    static bool isPrimaryTrayWindow(HWND hTray) {
        return hTray != nullptr && hTray == FindWindowW(L"Shell_TrayWnd", nullptr);
    }

    static void WorkerOneStep(SharedMemClient* shm, WorkerCtx* ctx) {
        try {
            HWND hTrayNow = FindWindowW(L"Shell_TrayWnd", nullptr);
            DWORD curTrayPid = 0;
            if (hTrayNow) GetWindowThreadProcessId(hTrayNow, &curTrayPid);
            if (curTrayPid != GetCurrentProcessId()) {
                g_bars.clear();
                return;
            }
            if (!shm->OpenExisting()) return;

            TMReserveShared* sh = shm->p;
            if (!sh) return;
            if (sh->magic != TM_SHARED_MAGIC || sh->version != TM_SHARED_VERSION) return;

            std::vector<HWND> trays;
            CollectAllTrays(trays);

            for (size_t i = 0; i < g_bars.size();) {
                auto& b = g_bars[i];
                bool found = false;
                for (HWND h : trays) { if (h == b->hTray) { found = true; break; } }
                if (!found || !IsWindow(b->hTray)) {
                    // 任务栏窗口消失前若曾写过预留属性，尽力投递一次恢复（原 XAML 对象若仍存活则被 ClearValue）
                    DispatchRestore(b);
                    g_bars.erase(g_bars.begin() + i);
                } else {
                    ++i;
                }
            }

            InterlockedExchange(&sh->explorerPid, static_cast<LONG>(GetCurrentProcessId()));
            InterlockedIncrement(&sh->dllHeartbeat);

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
            LONG slotSide = InterlockedCompareExchange(&sh->slotSide, 0, 0);

            RECT rcTargetTray{};
            if (hTargetTray) GetWindowRect(hTargetTray, &rcTargetTray);
            // 位置合理性同时兼容 TM 停靠在左半区（左对齐）与右半区（默认），只要窗口整体落在任务栏水平范围内
            bool posSane = hTargetTray &&
                (tmLeftPx >= static_cast<LONG>(rcTargetTray.left) - 4) &&
                (tmLeftPx + reqWidth <= static_cast<LONG>(rcTargetTray.right) + 4);
            bool wantEnable = (enabled == 1 && tmAlive && reqWidth >= 40 && reqWidth < 3000 && posSane);

            if (!wantEnable) {
                for (auto& b : g_bars) {
                    DispatchRestore(b);
                }
                InterlockedExchange(&sh->dllStatus, (g_restoreOutstanding.load() <= 0) ? 3 : 4);
                return;
            }

            ULONGLONG nowTick = GetTickCount64();
            bool anyApplied = false;

            for (HWND hTray : trays) {
                std::shared_ptr<BarState> bar;
                for (auto& b : g_bars) { if (b->hTray == hTray) { bar = b; break; } }
                if (!bar) {
                    bar = std::make_shared<BarState>();
                    bar->hTray = hTray;
                    g_bars.push_back(bar);
                }

                RECT rcTray{};
                if (!GetWindowRect(hTray, &rcTray)) continue;
                double scale = GetScaleForHwnd(hTray);

                if (bar->cachedSysLeftPx <= 0.0 || nowTick - bar->sysLeftTick > 2000) {
                    double q = QueryTraySystemLeftPx(hTray);
                    if (q > 0.0) bar->cachedSysLeftPx = q;
                    bar->sysLeftTick = nowTick;
                }

                // 处理上一帧上报的 XAML 对象失效（如切「背景透明」或 GDI/D2D 切换销毁重建窗口）：
                // 必须先投递 UI 线程任务注销旧 rep 上的 LayoutUpdated 并重置 eventHookActive，完成后再重新定位绑定新树
                if (bar->frameResetInFlight.load()) {
                    continue; // 等待旧订阅在 UI 线程注销完成，避免新旧 rep 事件交叉或漏挂
                }
                if (bar->frameDead.load()) {
                    bar->frameDead.store(false);
                    bar->frameResetInFlight.store(true);
                    auto cleanup = std::make_shared<FrameResetTask>(bar, bar->rep);
                    // 立即清空 worker 的旧指针并作废缓存（frame / rep 仅 worker 写；任务自持 oldRep 强引用不受影响）
                    bar->frame = nullptr;
                    bar->rep = nullptr;
                    bar->lastLocateTryTick = 0;
                    bar->lastPostedValid = false;

                    HWND hMsg = reinterpret_cast<HWND>(bar->hMsgWndAtomic.load());
                    bool posted = (hMsg && IsWindow(hMsg)) ? PostTaskAsync(hMsg, cleanup) : false;
                    if (posted) {
                        continue; // 等下一轮 frameResetInFlight 变为 false 后再 LocateMainFrameForTray
                    }
                    // 消息窗口不可用的回退路径：复位标记，下次绑定由 UI 线程的 EnsureLayoutEventHook 覆盖并挂新事件
                    bar->eventHookActive.store(false);
                    bar->cleanedNativeOnce.store(false);
                    bar->applied.store(false);
                    bar->frameResetInFlight.store(false);
                }

                // 若绑定对象存在但句柄已失效（极端情况），直接清理重新定位
                if (!bar->rep || !bar->frame) {
                    if (nowTick - bar->lastLocateTryTick > 2000) {
                        bar->lastLocateTryTick = nowTick;
                        LocateMainFrameForTray(hTray, bar);
                    }
                    if (!bar->rep || !bar->frame) continue;
                }

                if (!EnsureBarMsgWindow(hTray, bar, nowTick)) continue;

                bool isTmBar = (hTray == hTargetTray);
                double fbDip = isPrimaryTrayWindow(hTray) ? kSysTrayFallbackDip : kSecondaryTrayFallbackDip;
                double sysLeftPx = bar->cachedSysLeftPx > 0.0 ? bar->cachedSysLeftPx : (static_cast<double>(rcTray.right) - fbDip * scale);
                int mode = 0;
                double targetBoundaryPx = 0.0;
                if (isTmBar && slotSide == 1) {
                    // 左对齐分支：TM 在左侧，左保护红线 = TM 右边缘 + 间距（DIP 换算像素）
                    mode = 1;
                    targetBoundaryPx = static_cast<double>(tmLeftPx + reqWidth) + kGapDip * scale;
                } else if (isTmBar) {
                    // 右侧默认分支：右保护红线 = TM 左边缘 - 间距
                    mode = 0;
                    targetBoundaryPx = static_cast<double>(tmLeftPx) - kGapDip * scale;
                } else {
                    // 无 TM 屏：保护本屏托盘/时钟
                    mode = 0;
                    targetBoundaryPx = sysLeftPx - kGapDip * scale;
                }

                // 低频触发 + 输入变化即时触发：
                //   稳态下仅每 kSteadyCheckMs（1 秒）自检一次 MaxWidth 是否被外部重置；其余时刻不投递任何任务
                bool neverApplied = !bar->applied.load();
                bool inputChanged = !bar->lastPostedValid
                    || bar->lastPostedTargetPx != targetBoundaryPx
                    || bar->lastPostedMode != mode
                    || bar->lastPostedIsTm != isTmBar
                    || bar->lastPostedScale != scale
                    || bar->lastPostedSysLeftPx != sysLeftPx
                    || bar->lastPostedTrayRect.left != rcTray.left
                    || bar->lastPostedTrayRect.top != rcTray.top
                    || bar->lastPostedTrayRect.right != rcTray.right
                    || bar->lastPostedTrayRect.bottom != rcTray.bottom;
                bool steadyDue = (nowTick - bar->lastPostApplyTick >= kSteadyCheckMs);

                // UIA 查询应用按钮左右边界只在 worker 后台线程执行（UI 线程零 UIA 调用，杜绝 COM 重入与死锁）
                bool boundsChanged = false;
                {
                    double qMinL = 0.0, qMaxR = 0.0;
                    if (QueryAppButtonsBounds(hTray, qMinL, qMaxR)) {
                        boundsChanged = !bar->hasQueriedBoundsOnce
                            || std::abs(qMaxR - bar->lastQueriedMaxRight) > 3.0
                            || std::abs(qMinL - bar->lastQueriedMinLeft) > 3.0;
                        bar->evMinAppLeftPx.store(qMinL);
                        bar->evMaxAppRightPx.store(qMaxR);
                        bar->evBoundsValid.store(true);
                        bar->lastQueriedMinLeft = qMinL;
                        bar->lastQueriedMaxRight = qMaxR;
                        bar->hasQueriedBoundsOnce = true;
                    }
                }

                bar->evTargetPx.store(targetBoundaryPx);
                bar->evSysLeftPx.store(sysLeftPx);
                bar->evScale.store(scale);
                bar->evMode.store(mode);
                if ((neverApplied || inputChanged || steadyDue || boundsChanged) && !bar->applyInFlight.load()) {
                    auto task = std::make_shared<ApplyTask>(bar, bar->frame, bar->rep,
                        targetBoundaryPx, sysLeftPx, scale, mode);
                    bar->applyInFlight.store(true);
                    if (PostTaskAsync(bar->hMsgWnd, task)) {
                        bar->lastPostedValid = true;
                        bar->lastPostedTargetPx = targetBoundaryPx;
                        bar->lastPostedMode = mode;
                        bar->lastPostedIsTm = isTmBar;
                        bar->lastPostedScale = scale;
                        bar->lastPostedSysLeftPx = sysLeftPx;
                        bar->lastPostedTrayRect = rcTray;
                        bar->lastPostApplyTick = nowTick;
                        bar->evTargetPx.store(targetBoundaryPx);
                        bar->evSysLeftPx.store(sysLeftPx);
                        bar->evScale.store(scale);
                        bar->evMode.store(mode);
                        if (isTmBar) {
                            InterlockedExchange(&sh->slotLeftScreen, static_cast<LONG>(std::llround(targetBoundaryPx)));
                            InterlockedExchange(&sh->slotTrayLeft, static_cast<LONG>(std::llround(sysLeftPx)));
                        }
                    } else {
                        bar->applyInFlight.store(false);
                        bar->hMsgWnd = nullptr;
                        bar->lastMsgWndTryTick = 0;
                    }
                }
                if (bar->applied.load()) anyApplied = true;
            }

            InterlockedExchange(&sh->dllStatus, anyApplied ? 2 : 4);
        } catch (...) {}
    }

    static DWORD WINAPI ReserveWorkerThread(LPVOID) {
        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        (void)hrCo;
        auto shm = std::make_unique<SharedMemClient>();
        auto ctx = std::make_unique<WorkerCtx>();
        for (;;) {
            Sleep(kWorkerLoopSleepMs);
            try {
                WorkerOneStep(shm.get(), ctx.get());
            } catch (...) {}
        }
        CoUninitialize();
        return 0;
    }

    // ---------------- TAP COM 对象（标准外部 IXDE 激活入口，无 DLL 自注入） ----------------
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
        // 外部 InitializeXamlDiagnosticsEx 负责通过 COM 激活加载，本模块严禁在 DllMain 内自起线程自注入
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
