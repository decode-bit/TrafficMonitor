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
//      - 【纯原生居中态（默认）】：rep 的 Margin、RenderTransform 与 MaxWidth 均保持 ClearValue（原生初始状态），
//        左停靠 TM 如同恒定宽度的原生小组件：只要按钮群未逼近保护红线，其他按钮位置与宽度与退出 TM 完全一致（ΔX=0, ΔW=0）。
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

#undef GetCurrentTime
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>

#include <algorithm>
#include <atomic>
#include <chrono>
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
    const LONG TM_SHARED_VERSION = 8;

    // ---------------- 统一 DPI 缩放常数（全部以 DIP 为基准，像素值 = DIP * scale，scale = DPI / 96.0） ----------------
    constexpr double kGapDip = 8.0;               // 右保护/时钟安全间距（DIP）：200% 缩放 = 16px
    constexpr double kLeftGapDip = 8.0;           // 左停靠固定槽位与 TM 右缘的安全间距（DIP）：200% 缩放 = 16px
    constexpr double kRightTrayGapDip = 8.0;      // 满溢时按钮右缘与系统托盘/时钟的安全间距（DIP）：200% 缩放 = 16px
    constexpr double kSysTrayFallbackDip = 469.0;          // 主屏系统托盘区兜底宽（DIP）
    constexpr double kSecondaryTrayFallbackDip = 120.0;    // 副屏任务栏托盘/时钟兜底宽（DIP）：副屏托盘一般明显窄于主屏，避免兜底过大误压按钮
    constexpr double kNonCompactMinLeftDip = 20.0;         // 包含「开始」按钮时的退出紧凑确认下限（DIP）：紧凑态下开始按钮贴近容器左缘 ~0 DIP
    constexpr double kNonCompactMinLeftFallbackDip = 60.0; // 未匹配到「开始」按钮时的退出紧凑兜底阈值（DIP）
    constexpr double kStartBtnFallbackDip = 48.0;          // 未匹配到「开始」按钮时的左缘宽度兜底扣除（DIP）
    constexpr double kNativeExitBufferDip = 45.0;          // 右保护退出纯原生态时，对原生居中右缘的额外安全缓冲（DIP）
    constexpr double kSysExtraDip = 57.5;         // 原生排布器内部右侧系统预留附加量（DIP）：trayZone + 该值 = 紧凑模式内部右边界扣除量 R_true
    constexpr double kMinSysZoneDip = 100.0;      // R_true 下限（DIP）
    constexpr double kEnterSlackDip = 3.0;        // 切入单边预留态触发余量（DIP）：右边缘距保护红线仅余约 6px（200% 缩放）时切入
    constexpr double kLeftEnterSlackDip = 28.0;   // 左停靠 GPU 锁步提前臂装余量（DIP）：200% 下 56px；未撞线前表达式恒输出 0，零提前跳动
    constexpr double kExitHystDip = 90.0;         // 切回纯原生居中态迟滞带宽（DIP）：需退至保护红线内 180px（200% 缩放）以外才还原，彻底防振荡
    constexpr ULONGLONG kEventThrottleMs = 40;    // LayoutUpdated 唤醒 worker 的最小间隔（毫秒）：高频布局变化合并去抖
    constexpr ULONGLONG kLayoutSettleMs = 180;    // LayoutUpdated 触发后的一次性动画落稳复扫延时（毫秒）
    constexpr UINT_PTR kLeftSwapTimerId = 0x544D11; // 左停靠 GPU 锁步动画落稳后切换 RenderTransform 的定时器 ID
    constexpr UINT kLeftSwapDelayMs = 420;        // GPU ExpressionAnimation 锁步时长（毫秒）
    constexpr ULONGLONG kExitConfirmMs = 220;     // 退场连续满足条件防抖时长（毫秒），避免关窗瞬间收缩误判早退乒乓
    constexpr DWORD kWorkerIdleWaitMs = 250;      // 工作线程空闲唤醒周期（毫秒，仅查共享内存心跳与开关，不扫 UIA）
    constexpr ULONGLONG kSteadyCheckMs = 2000;    // 稳态低频 UI 线程幂等自检周期（毫秒）
    constexpr ULONGLONG kIdleUiaFallbackMs = 5000;// 事件钩子正常时，空闲防御性 UIA 兜底周期（毫秒）
    constexpr ULONGLONG kSysTrayRefreshMs = 5000; // 空闲时刷新系统托盘左边界的周期（毫秒）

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
        volatile LONG rootRefreshReq;    // DLL 写入：请求主程序重新触发 IXDE 刷新视觉树根缓存
        volatile LONG rootRefreshAck;    // DLL 写入：已完成刷新并确认的请求序号
        volatile LONG startLeftScreen;     // DLL 写入：目标任务栏「开始」按钮当前真实屏幕左边缘 X（像素）
        volatile LONG nativeTooltipReady;  // DLL 写入：1 = 原生 XAML ToolTip 就绪
        volatile LONG tooltipVisible;      // 主程序写入：1 = 显示，0 = 隐藏
        volatile LONG tooltipSeq;          // 主程序写入：每次更新递增
        volatile LONG tooltipAnchorLeft;   // 主程序写入：TM 屏幕左边缘（像素）
        volatile LONG tooltipAnchorTop;    // 主程序写入：TM 屏幕上边缘（像素）
        volatile LONG tooltipAnchorWidth;  // 主程序写入：TM 宽度（像素）
        volatile LONG tooltipAnchorHeight; // 主程序写入：TM 高度（像素）
        wchar_t tooltipText[2048];         // 主程序写入：UTF-16 提示正文（'\0' 结尾）
    };
#pragma pack(pop)

    static HMODULE g_hModule = nullptr;
    static std::mutex g_diagMtx;
    static com_ptr<IXamlDiagnostics> g_diag = nullptr;
    static std::mutex g_resolveMtx;
    static std::atomic<uint64_t> g_rootsGeneration{0};
    static std::atomic<HANDLE> g_hWakeWorker{nullptr};
    static std::atomic<int> g_restoreOutstanding{0};

    static void WakeWorker() {
        HANDLE h = g_hWakeWorker.load();
        if (h) SetEvent(h);
    }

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
        HANDLE hExtWake = nullptr;
        TMReserveShared* p = nullptr;

        bool OpenExisting() {
            DWORD sid = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &sid);
            if (!p) {
                std::wstring name = L"Local\\TMReserveShared_v8_S" + std::to_wstring(sid);
                // 仅需读写权限，配合外部 SECURITY_ATTRIBUTES（DACL 含 AU + Medium IL 标签），兼容 Medium/High IL
                hMap = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
                if (!hMap) return false;
                p = reinterpret_cast<TMReserveShared*>(MapViewOfFile(hMap, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(TMReserveShared)));
                if (!p) { CloseHandle(hMap); hMap = nullptr; return false; }
            }
            if (!hExtWake) {
                std::wstring wakeName = L"Local\\TMReserveWake_v8_S" + std::to_wstring(sid);
                hExtWake = OpenEventW(SYNCHRONIZE, FALSE, wakeName.c_str());
            }
            return true;
        }
        ~SharedMemClient() {
            if (hExtWake) CloseHandle(hExtWake);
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

    struct BarState;
    static std::mutex g_leftSwapMtx;
    static std::map<HWND, std::weak_ptr<BarState>> g_leftSwapMap;
    static void OnLeftSwapTimer(HWND hMsg);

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
        if (msg == WM_TIMER && wParam == kLeftSwapTimerId) {
            OnLeftSwapTimer(hWnd);
            return 0;
        }
        if (msg == WM_NCDESTROY) {
            KillTimer(hWnd, kLeftSwapTimerId);
            {
                std::lock_guard<std::mutex> lk(g_leftSwapMtx);
                g_leftSwapMap.erase(hWnd);
            }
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

        // 应用按钮（含开始/搜索/任务视图）左右边界缓存：由 worker 后台线程查 UIA 后原子写入，UI 线程仅原子读取（UI 线程零 UIA 调用）
        std::atomic<double> evMinAppLeftPx{0.0};
        std::atomic<double> evMaxAppRightPx{0.0};
        std::atomic<double> evStartLeftPx{0.0};
        std::atomic<bool> evHasStartBtn{false};
        std::atomic<bool> evBoundsValid{false};

        // 仅由 UI 线程任务内读写（worker 绝不读写该字段）
        double lastAppliedMaxWDip = -1.0;           // 兼容保留字段
        bool useMarginReserve = false;              // 双态状态：false=纯原生居中态(ClearValue)，true=单边 Margin 预留态
        int lastAppliedMode = -1;                   // 上次施加的保护模式（0=右保护，1=左保护），切换时强制 ClearValue 防残留
        ULONGLONG marginReserveEnterTick = 0;       // 切入左停靠预留态的时间戳（用于最短 600ms 驻留防抖）
        ULONGLONG exitClearSinceTick = 0;           // 左停靠退场条件首次连续满足的时间戳（UI 线程专用）
        std::atomic<bool> exitConfirmPending{false}; // 供 worker 线程只读：等待 220ms 退场确认期间加密复核
        uint64_t leftSwapGen = 0;                   // 左停靠 GPU 锁步动画代号
        bool leftAnimActive = false;                // 正在播放 420ms GPU ExpressionAnimation 锁步
        bool leftAnimForEnter = false;              // true=入场等待切给 RenderTransform，false=退场等待清零 Translation
        double leftPendingShiftDip = 0.0;           // 入场动画完成后要写入 RenderTransform.X 的平移量（DIP）
        double lastAppliedLeftShiftDip = -1.0;      // 当前 RenderTransform 静态平移量（-1 表示未设置）
        double observedNativeRightGapPx = 0.0;      // 纯原生态右贴托盘时实测的原生右侧留白（px，0 表示尚未测得）
        double appliedReclaimDip = 0.0;             // 左停靠预留态当前回收的右侧留白（DIP）
        double lastGeomTrayLeftPx = -1.0;           // 用于检测任务栏位置/宽度/DPI 变化以重置实测留白
        double lastGeomTrayRightPx = -1.0;
        double lastGeomScale = 0.0;
        std::atomic<bool> leftAnimActiveAtomic{false}; // 供 worker 线程只读：动画期间锁定上报 startLeftScreen
        std::atomic<LONG> leftAnimLockScreenX{0};      // 动画期间上报给 TM 的稳定开始按钮屏幕 X
        Thickness origMargin{0, 0, 0, 0};           // 首次 ClearValue 后的原生 Margin
        double lastAppliedMarginRightDip = -1.0;    // 单边预留态幂等缓存（-1 表示当前为纯原生 ClearValue）
        double lastAppliedMarginLeftDip = -1.0;
        std::shared_ptr<FrameworkElement> evRep;    // 仅 UI 线程读写的事件回调保活引用（worker 不碰）
        winrt::event_token layoutUpdatedToken{};    // LayoutUpdated 订阅句柄（UI 线程注册/注销）
        std::shared_ptr<Controls::Primitives::Popup> nativeTipPopup; // 仅 UI 线程读写：explorer 原生 XAML 浮动弹窗（AcrylicBrush + ThemeShadow）
        std::shared_ptr<Controls::Border> nativeTipBorder;           // 仅 UI 线程读写
        std::shared_ptr<Controls::Border> nativeTipNoiseLayer;       // 仅 UI 线程读写：1:1 物理像素磨砂微噪点层
        std::shared_ptr<Media::Imaging::WriteableBitmap> nativeTipNoiseBmp; // 仅 UI 线程读写
        std::shared_ptr<Media::ScaleTransform> nativeTipNoiseScale;  // 仅 UI 线程读写：按 DPI 反向缩放噪点
        std::shared_ptr<Controls::TextBlock> nativeTipText;          // 仅 UI 线程读写
        ElementTheme lastNativeTipTheme = ElementTheme::Default;     // 仅 UI 线程读写
        bool nativeTipOpen = false;                 // 仅 UI 线程读写
        bool nativeTipClosing = false;              // 仅 UI 线程读写：正在播放淡出动画
        HWND nativeTipPopupHwnd = nullptr;          // 仅 UI 线程读写：本 Popup 对应的 Xaml_WindowedPopupClass 句柄
        winrt::event_token nativeTipOpenedToken{};  // 仅 UI 线程读写：Popup::Opened 事件订阅句柄
        int nativeTipExpectedCenterX = 0;           // 仅 UI 线程读写：期望弹窗中心 X（物理像素）
        int nativeTipExpectedBottomY = 0;           // 仅 UI 线程读写：期望弹窗底边 Y（物理像素）
        uint64_t nativeTipAnimGen = 0;              // 仅 UI 线程读写：动画代号（快速重悬停取消旧关闭回调）
        std::wstring lastNativeTipText;             // 仅 UI 线程读写
        RECT lastNativeTipAnchor{};                 // 仅 UI 线程读写
        std::atomic<bool> nativeTipOpenAtomic{false}; // 跨线程只读：Popup 打开期间跳过 UIA 扫描防遮蔽误判
        std::atomic<bool> nativeTipFailed{false};   // 跨线程只读：创建/打开原生 Popup 抛异常后自动退回 Win32 兜底
        std::atomic<bool> eventHookActive{false};   // 事件订阅是否有效（跨线程只读检查）
        std::atomic<bool> layoutDirty{false};       // LayoutUpdated 置位，由 worker 唤醒消费并先查 UIA 再投递 ApplyTask
        std::atomic<ULONGLONG> lastLayoutWakeTick{0}; // LayoutUpdated 唤醒 worker 的去抖时间戳
        std::atomic<ULONG_PTR> hMsgWndAtomic{0};    // 消息窗口句柄的原子镜像（供非 worker 线程安全读取）

        // 仅 worker 线程读写的调度缓存
        double cachedSysLeftPx = 0.0;
        ULONGLONG sysLeftTick = 0;
        ULONGLONG lastLocateTryTick = 0;
        int locateFailCount = 0;
        ULONGLONG lastPostApplyTick = 0;
        ULONGLONG lastBoundsQueryTick = 0;
        ULONGLONG settleDueTick = 0;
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
        bool lastPostedCenterAligned = true;
        LONG lastPostedTooltipSeq = -1;
        bool lastPostedTooltipVis = false;
    };

    static std::vector<std::shared_ptr<BarState>> g_bars;   // 仅 worker 线程访问

    struct CandInfo {
        bool hasScreenRect = false;
        double rectX = 0.0;
        double rectY = 0.0;
        double rectW = 0.0;
        double rectH = 0.0;
        double xamlScale = 0.0;
        bool hasPrimaryMarker = false;
        std::vector<std::wstring> btnAutoIds;
    };

    // 定位绑定上下文（堆分配，shared_ptr 管理，引导任务按值捕获 shared_ptr）
    struct LocateCtx {
        double scale = 1.0;
        double trayWinWidthPx = 0.0;
        std::vector<void*> excludedFrames;
        std::vector<std::shared_ptr<FrameworkElement>> cands;
        std::vector<CandInfo> candInfos;
        int matchedIndex = -1;
        bool bound = false;
        std::shared_ptr<FrameworkElement> outFrame;
        std::shared_ptr<FrameworkElement> outRep;
    };

    // 注意：IXamlDiagnostics 仅在其原生 SetSite 调用上下文内能可靠解析 InstanceHandle，
    // 跨线程或经 Win32 消息钩子调用时会对所有句柄返回 E_NOTFOUND (0x80070490)。
    // 因此在 SetSite 内一次性将句柄解析为 XAML FrameworkElement 对象并缓存，后续仅遍历对象树，不再调用 GetIInspectableFromHandle。
    static std::mutex g_cachedRootsMtx;
    static std::vector<std::shared_ptr<FrameworkElement>> g_cachedRoots;

    static void ResolveAndCacheVisualRoots(const com_ptr<IXamlDiagnostics>& diag) {
        if (!diag) return;
        std::lock_guard<std::mutex> resolveLk(g_resolveMtx);
        try {
            std::vector<std::shared_ptr<FrameworkElement>> newRoots;
            auto snapTmp = std::make_shared<TreeSnapshot>();
            auto wTmp = winrt::make_self<Watcher>(snapTmp);
            com_ptr<IVisualTreeService3> svc;
            try { svc = diag.as<IVisualTreeService3>(); } catch (...) {}
            bool advOk = false;
            if (svc && wTmp) {
                try { advOk = SUCCEEDED(svc->AdviseVisualTreeChange(wTmp.get())); } catch (...) {}
            }
            if (advOk) {
                ULONGLONG t0 = GetTickCount64();
                size_t lastCount = 0;
                ULONGLONG lastChangeTick = t0;
                while (GetTickCount64() - t0 < 1800) {
                    size_t cnt = 0;
                    {
                        std::lock_guard<std::mutex> lk(snapTmp->lock);
                        cnt = snapTmp->taskbarFrames.size() + snapTmp->trayFrames.size();
                    }
                    if (cnt != lastCount) { lastCount = cnt; lastChangeTick = GetTickCount64(); }
                    // Once we have handles and they have stayed stable for 250ms, initial push is complete
                    if (cnt >= 2 && GetTickCount64() - lastChangeTick >= 250) break;
                    Sleep(25);
                }
            }

            std::vector<InstanceHandle> handles;
            {
                std::lock_guard<std::mutex> lk(snapTmp->lock);
                handles = snapTmp->taskbarFrames;
                for (auto h : snapTmp->trayFrames) handles.push_back(h);
            }

            for (InstanceHandle h : handles) {
                try {
                    ::IInspectable* raw = nullptr;
                    if (FAILED(diag->GetIInspectableFromHandle(h, &raw)) || !raw) continue;
                    winrt::com_ptr<::IInspectable> ins; ins.attach(raw);
                    void* abi = nullptr;
                    if (FAILED(ins.get()->QueryInterface(winrt::guid_of<FrameworkElement>(), &abi)) || !abi) continue;
                    FrameworkElement fe{abi, take_ownership_from_abi};
                    newRoots.push_back(std::make_shared<FrameworkElement>(fe));
                    try {
                        auto pObj = fe.Parent();
                        if (pObj) {
                            auto pFe = pObj.try_as<FrameworkElement>();
                            if (pFe) newRoots.push_back(std::make_shared<FrameworkElement>(pFe));
                        }
                    } catch (...) {}
                } catch (...) {}
            }

            if (svc && wTmp) {
                try { svc->UnadviseVisualTreeChange(wTmp.get()); } catch (...) {}
            }

            if (!newRoots.empty()) {
                std::vector<std::shared_ptr<FrameworkElement>> dedup;
                std::vector<void*> seen;
                for (auto& f : newRoots) {
                    if (!f || !*f) continue;
                    void* key = winrt::get_abi(*f);
                    bool dup = false;
                    for (void* k : seen) { if (k == key) { dup = true; break; } }
                    if (!dup) { seen.push_back(key); dedup.push_back(f); }
                }
                {
                    std::lock_guard<std::mutex> lk(g_cachedRootsMtx);
                    g_cachedRoots = dedup;
                }
                g_rootsGeneration.fetch_add(1);
                WakeWorker();
            }
        } catch (...) {}
    }

    static void WalkTreeForFrame(const FrameworkElement& node, int depth, const std::function<void(const FrameworkElement&)>& visitor) {
        if (!node || depth > 10) return;
        try {
            visitor(node);
            int nc = Media::VisualTreeHelper::GetChildrenCount(node);
            for (int i = 0; i < nc && i < 60; ++i) {
                try {
                    auto ch = Media::VisualTreeHelper::GetChild(node, i).try_as<FrameworkElement>();
                    if (ch) WalkTreeForFrame(ch, depth + 1, visitor);
                } catch (...) {}
            }
        } catch (...) {}
    }

    static bool HasPrimaryTrayMarker(const FrameworkElement& root, int depth, int& visited) {
        if (!root || depth > 10 || visited >= 250) return false;
        ++visited;
        std::wstring cn = SafeClassName(root);
        if (cn == L"SystemTray.NormalButton" || cn == L"SystemTray.ShowDesktopButton" ||
            cn == L"SystemTray.AccentButton" || cn == L"SystemTray.OmniButtonRight" ||
            cn == L"SystemTray.ChevronIconView") {
            return true;
        }
        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return false; }
        for (int i = 0; i < n && i < 60 && visited < 250; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch && HasPrimaryTrayMarker(ch, depth + 1, visited)) return true;
            } catch (...) {}
        }
        return false;
    }

    static void CollectButtonAutoIds(const FrameworkElement& root, std::vector<std::wstring>& out, int depth) {
        if (!root || depth > 9 || out.size() >= 16) return;
        std::wstring cn = SafeClassName(root);
        if (cn == L"Taskbar.TaskListButton") {
            try {
                if (root.Visibility() == Visibility::Visible && root.ActualWidth() > 10.0) {
                    std::wstring aid = Automation::AutomationProperties::GetAutomationId(root).c_str();
                    if (!aid.empty() && out.size() < 16) out.push_back(std::move(aid));
                }
            } catch (...) {}
            return;
        }
        if (cn == L"Taskbar.TaskListButtonPanel") return;

        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(root); } catch (...) { return; }
        for (int i = 0; i < n && i < 50 && out.size() < 16; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(root, i).try_as<FrameworkElement>();
                if (ch) CollectButtonAutoIds(ch, out, depth + 1);
            } catch (...) {}
        }
    }

    static void CollectCandidatesImpl(const std::shared_ptr<LocateCtx>& lp) {
        if (!lp) return;
        try {
            std::vector<std::shared_ptr<FrameworkElement>> roots;
            {
                std::lock_guard<std::mutex> lk(g_cachedRootsMtx);
                roots = g_cachedRoots;
            }
            std::vector<FrameworkElement> rawList;
            auto pushIfFrame = [&](const FrameworkElement& ch) {
                try {
                    if (!ch || SafeClassName(ch) != L"Taskbar.TaskbarFrame") return;
                    if (!ch.IsLoaded()) return;
                    if (!MatchMainFrame(ch, lp->trayWinWidthPx, lp->scale)) return;
                    rawList.push_back(ch);
                } catch (...) {}
            };

            for (auto& r : roots) {
                if (!r) continue;
                WalkTreeForFrame(*r, 0, pushIfFrame);
            }

            std::vector<void*> seen;
            for (auto& ch : rawList) {
                try {
                    void* key = winrt::get_abi(ch);
                    if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
                    if (std::find(lp->excludedFrames.begin(), lp->excludedFrames.end(), key) != lp->excludedFrames.end()) continue;
                    seen.push_back(key);

                    CandInfo info;
                    try {
                        auto xr = ch.XamlRoot();
                        if (xr) info.xamlScale = xr.RasterizationScale();
                    } catch (...) {}
                    try {
                        auto peer = Automation::Peers::FrameworkElementAutomationPeer::FromElement(ch);
                        if (!peer) peer = Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(ch);
                        if (peer) {
                            auto r = peer.GetBoundingRectangle();
                            if (r.Width > 10.0f && r.Height > 10.0f) {
                                info.hasScreenRect = true;
                                info.rectX = r.X;
                                info.rectY = r.Y;
                                info.rectW = r.Width;
                                info.rectH = r.Height;
                            }
                        }
                    } catch (...) {}
                    try {
                        FrameworkElement islandRoot = ch;
                        for (int up = 0; up < 8; ++up) {
                            auto parentObj = Media::VisualTreeHelper::GetParent(islandRoot);
                            if (!parentObj) break;
                            auto parentFe = parentObj.try_as<FrameworkElement>();
                            if (!parentFe) break;
                            islandRoot = parentFe;
                        }
                        int visited = 0;
                        info.hasPrimaryMarker = HasPrimaryTrayMarker(islandRoot, 0, visited);
                    } catch (...) {}
                    try {
                        CollectButtonAutoIds(ch, info.btnAutoIds, 0);
                    } catch (...) {}

                    lp->cands.push_back(std::make_shared<FrameworkElement>(ch));
                    lp->candInfos.push_back(std::move(info));
                } catch (...) {}
            }
        } catch (...) {}
    }

    static bool isPrimaryTrayWindow(HWND hTray);

    // 仅 worker 线程调用：复用单线程进程内 UIA 实例
    static IUIAutomation* GetWorkerUia() {
        static IUIAutomation* s_pUia = nullptr;
        if (!s_pUia) {
            IUIAutomation* rawUia = nullptr;
            HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rawUia));
            if (FAILED(hr) || !rawUia) return nullptr;
            s_pUia = rawUia;
        }
        return s_pUia;
    }

    // 仅 worker 线程调用（作为 GetBoundingRectangle 全部失败时的兜底）
    static void QueryTaskListButtonAutoIds(HWND hTray, std::vector<std::wstring>& outIds) {
        outIds.clear();
        if (!hTray || !IsWindow(hTray)) return;
        IUIAutomation* pUia = GetWorkerUia();
        if (!pUia) return;

        IUIAutomationElement* pTrayEl = nullptr;
        IUIAutomationCondition* pCond = nullptr;
        IUIAutomationElementArray* pArr = nullptr;
        VARIANT v;
        VariantInit(&v);
        try {
            if (SUCCEEDED(pUia->ElementFromHandle(hTray, &pTrayEl)) && pTrayEl) {
                v.vt = VT_BSTR;
                v.bstrVal = SysAllocString(L"Taskbar.TaskListButtonAutomationPeer");
                if (SUCCEEDED(pUia->CreatePropertyCondition(UIA_ClassNamePropertyId, v, &pCond)) && pCond &&
                    SUCCEEDED(pTrayEl->FindAll(TreeScope_Descendants, pCond, &pArr)) && pArr) {
                    int len = 0;
                    pArr->get_Length(&len);
                    for (int i = 0; i < len && i < 64; ++i) {
                        IUIAutomationElement* pEl = nullptr;
                        if (SUCCEEDED(pArr->GetElement(i, &pEl)) && pEl) {
                            BSTR bstrId = nullptr;
                            if (SUCCEEDED(pEl->get_CurrentAutomationId(&bstrId)) && bstrId && bstrId[0] != L'\0') {
                                outIds.emplace_back(bstrId);
                            }
                            if (bstrId) SysFreeString(bstrId);
                            pEl->Release();
                        }
                    }
                }
            }
        } catch (...) {}
        if (pArr) pArr->Release();
        if (pCond) pCond->Release();
        if (pTrayEl) pTrayEl->Release();
        VariantClear(&v);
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

    static bool LocateMainFrameForTray(HWND hTray, const std::shared_ptr<BarState>& bar) {
        if (!bar || !hTray) {
            return false;
        }
        bool rootsEmpty = false;
        {
            std::lock_guard<std::mutex> lk(g_cachedRootsMtx);
            rootsEmpty = g_cachedRoots.empty();
        }
        if (rootsEmpty) return false;

        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return false;
        double trayW = static_cast<double>(rcTray.right - rcTray.left);
        double scale = GetScaleForHwnd(hTray);

        auto ctx = std::make_shared<LocateCtx>();
        ctx->scale = scale;
        ctx->trayWinWidthPx = trayW;
        for (auto& b : g_bars) {
            if (b && b->hTray != hTray && b->frame && *(b->frame) && IsWindow(b->hTray)) {
                try { ctx->excludedFrames.push_back(winrt::get_abi(*(b->frame))); } catch (...) {}
            }
        }

        bool colOk = RunBootSync(hTray, [ctx]() { CollectCandidatesImpl(ctx); }, 6000);
        if (!colOk || ctx->cands.empty() || ctx->candInfos.size() != ctx->cands.size()) {
            return false;
        }

        auto scaleCompatible = [scale](const CandInfo& info) -> bool {
            return (info.xamlScale <= 0.1) || (std::abs(info.xamlScale - scale) <= 0.15);
        };

        int bestIdx = -1;
        bool anyScreenRect = false;
        for (const auto& info : ctx->candInfos) {
            if (info.hasScreenRect) { anyScreenRect = true; break; }
        }

        // 1) 物理像素真实虚拟屏幕矩形匹配（AutomationPeer::GetBoundingRectangle）
        if (anyScreenRect) {
            double bestScore = 1e18;
            for (size_t i = 0; i < ctx->candInfos.size(); ++i) {
                const auto& info = ctx->candInfos[i];
                if (!info.hasScreenRect || !scaleCompatible(info)) continue;
                double dx = std::abs(info.rectX - static_cast<double>(rcTray.left));
                double dy = std::abs(info.rectY - static_cast<double>(rcTray.top));
                double dw = std::abs(info.rectW - trayW);
                if (dx <= 48.0 && dy <= 48.0 && dw <= 64.0) {
                    double score = dx + dy * 2.0 + dw;
                    if (score < bestScore) { bestScore = score; bestIdx = static_cast<int>(i); }
                }
            }
            // 2) DIP 缩放后屏幕矩形兜底匹配
            if (bestIdx < 0) {
                bestScore = 1e18;
                for (size_t i = 0; i < ctx->candInfos.size(); ++i) {
                    const auto& info = ctx->candInfos[i];
                    if (!info.hasScreenRect || !scaleCompatible(info)) continue;
                    double dx = std::abs(info.rectX * scale - static_cast<double>(rcTray.left));
                    double dy = std::abs(info.rectY * scale - static_cast<double>(rcTray.top));
                    double dw = std::abs(info.rectW * scale - trayW);
                    if (dx <= 48.0 * scale && dy <= 48.0 * scale && dw <= 64.0 * scale) {
                        double score = dx + dy * 2.0 + dw;
                        if (score < bestScore) { bestScore = score; bestIdx = static_cast<int>(i); }
                    }
                }
            }
        }

        // 3) 若屏幕矩形匹配均未命中（例如 XAML Island 返回局部坐标），依次按缩放、主副屏特征、UIA AutomationId 重合度及 HelpText 探针兜底
        if (bestIdx < 0) {
            std::vector<size_t> pool;
            for (size_t i = 0; i < ctx->candInfos.size(); ++i) {
                if (scaleCompatible(ctx->candInfos[i])) pool.push_back(i);
            }
            if (pool.empty()) {
                for (size_t i = 0; i < ctx->candInfos.size(); ++i) pool.push_back(i);
            }

            if (pool.size() == 1) {
                bestIdx = static_cast<int>(pool[0]);
            }

            if (bestIdx < 0 && pool.size() > 1) {
                bool wantPrimary = isPrimaryTrayWindow(hTray);
                std::vector<size_t> filtered;
                for (size_t idx : pool) {
                    if (ctx->candInfos[idx].hasPrimaryMarker == wantPrimary) filtered.push_back(idx);
                }
                if (!filtered.empty()) pool = std::move(filtered);
                if (pool.size() == 1) {
                    bestIdx = static_cast<int>(pool[0]);
                }
            }

            if (bestIdx < 0 && pool.size() > 1) {
                std::vector<std::wstring> uiaIds;
                QueryTaskListButtonAutoIds(hTray, uiaIds);
                if (!uiaIds.empty()) {
                    int bestOverlap = -1;
                    int tieIdx = -1;
                    bool tied = false;
                    for (size_t idx : pool) {
                        int overlap = 0;
                        for (const auto& cid : ctx->candInfos[idx].btnAutoIds) {
                            if (std::find(uiaIds.begin(), uiaIds.end(), cid) != uiaIds.end()) ++overlap;
                        }
                        if (overlap > bestOverlap) {
                            bestOverlap = overlap;
                            tieIdx = static_cast<int>(idx);
                            tied = false;
                        } else if (overlap == bestOverlap) {
                            tied = true;
                        }
                    }
                    if (bestOverlap > 0 && !tied) {
                        bestIdx = tieIdx;
                    }
                }
            }

            // 同分辨率双屏且托盘特征与按钮 ID 仍无法唯一区分时，仅对平局候选施加临时 AutomationProperties::HelpText 探针（不改 Name），并在返回前无条件还原
            if (bestIdx < 0 && pool.size() > 1) {
                struct ProbeState {
                    std::vector<size_t> indices;
                    std::vector<std::wstring> origHelpTexts;
                    std::vector<std::wstring> tags;
                    std::vector<bool> mutated;
                };
                auto ps = std::make_shared<ProbeState>();
                ps->indices = pool;
                ps->origHelpTexts.resize(pool.size());
                ps->tags.resize(pool.size());
                ps->mutated.assign(pool.size(), false);
                ULONGLONG tick = GetTickCount64();
                for (size_t k = 0; k < pool.size(); ++k) {
                    ps->tags[k] = L"TMResProbe_" + std::to_wstring(tick) + L"_" + std::to_wstring(pool[k]);
                }

                bool setOk = RunBootSync(hTray, [ctx, ps]() {
                    for (size_t k = 0; k < ps->indices.size(); ++k) {
                        size_t idx = ps->indices[k];
                        if (idx >= ctx->cands.size() || !ctx->cands[idx] || !*(ctx->cands[idx])) continue;
                        try {
                            auto fe = *(ctx->cands[idx]);
                            ps->origHelpTexts[k] = Automation::AutomationProperties::GetHelpText(fe).c_str();
                            Automation::AutomationProperties::SetHelpText(fe, ps->tags[k]);
                            ps->mutated[k] = true;
                        } catch (...) {}
                    }
                }, 3000);

                if (setOk) {
                    IUIAutomation* pUia = GetWorkerUia();
                    if (pUia) {
                        for (int attempt = 0; attempt < 3 && bestIdx < 0; ++attempt) {
                            if (attempt > 0) Sleep(40);
                            IUIAutomationElement* pTrayEl = nullptr;
                            if (SUCCEEDED(pUia->ElementFromHandle(hTray, &pTrayEl)) && pTrayEl) {
                                for (size_t k = 0; k < ps->indices.size(); ++k) {
                                    if (!ps->mutated[k]) continue;
                                    VARIANT vTag;
                                    VariantInit(&vTag);
                                    vTag.vt = VT_BSTR;
                                    vTag.bstrVal = SysAllocString(ps->tags[k].c_str());
                                    IUIAutomationCondition* pCond = nullptr;
                                    IUIAutomationElement* pHit = nullptr;
                                    if (SUCCEEDED(pUia->CreatePropertyCondition(UIA_HelpTextPropertyId, vTag, &pCond)) && pCond &&
                                        SUCCEEDED(pTrayEl->FindFirst(TreeScope_Descendants, pCond, &pHit)) && pHit) {
                                        bestIdx = static_cast<int>(ps->indices[k]);
                                        pHit->Release();
                                    }
                                    if (pCond) pCond->Release();
                                    VariantClear(&vTag);
                                    if (bestIdx >= 0) break;
                                }
                                pTrayEl->Release();
                            }
                        }
                    }
                }

                // 无条件还原所有被修改的 HelpText（原为空则 ClearValue）
                (void)RunBootSync(hTray, [ctx, ps]() {
                    for (size_t k = 0; k < ps->indices.size(); ++k) {
                        if (!ps->mutated[k]) continue;
                        size_t idx = ps->indices[k];
                        if (idx >= ctx->cands.size() || !ctx->cands[idx] || !*(ctx->cands[idx])) continue;
                        try {
                            auto fe = *(ctx->cands[idx]);
                            if (ps->origHelpTexts[k].empty()) {
                                fe.ClearValue(Automation::AutomationProperties::HelpTextProperty());
                            } else {
                                Automation::AutomationProperties::SetHelpText(fe, ps->origHelpTexts[k]);
                            }
                        } catch (...) {}
                    }
                }, 3000);
            }
        }

        ctx->matchedIndex = bestIdx;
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
            bar->hasQueriedBoundsOnce = false;
            bar->lastBoundsQueryTick = 0;
            bar->settleDueTick = 0;
            bar->layoutDirty.store(false);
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
    // 同时纳入 Taskbar.TaskListButtonAutomationPeer 以及 StartButton / SearchButton / TaskViewButton（不包含 WidgetsButton 与 SystemTray.*）
    static bool QueryAppButtonsBounds(HWND hTray, double scale, double& outMinLeft, double& outMaxRight, bool& outHasStart, double& outStartLeft) {
        outMinLeft = 0.0; outMaxRight = 0.0; outHasStart = false; outStartLeft = 0.0;
        if (!hTray || !IsWindow(hTray)) return false;
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return false;

        IUIAutomation* pUia = GetWorkerUia();
        if (!pUia) return false;

        IUIAutomationElement* pTrayEl = nullptr;
        IUIAutomationCondition* pC1 = nullptr;
        IUIAutomationCondition* pC2 = nullptr;
        IUIAutomationCondition* pC3 = nullptr;
        IUIAutomationCondition* pC4 = nullptr;
        IUIAutomationCondition* pOr1 = nullptr;
        IUIAutomationCondition* pOr2 = nullptr;
        IUIAutomationCondition* pCond = nullptr;
        IUIAutomationElementArray* pArr = nullptr;
        bool ok = false;
        VARIANT v1, v2, v3, v4;
        VariantInit(&v1);
        VariantInit(&v2);
        VariantInit(&v3);
        VariantInit(&v4);
        try {
            if (SUCCEEDED(pUia->ElementFromHandle(hTray, &pTrayEl)) && pTrayEl) {
                v1.vt = VT_BSTR; v1.bstrVal = SysAllocString(L"Taskbar.TaskListButtonAutomationPeer");
                v2.vt = VT_BSTR; v2.bstrVal = SysAllocString(L"StartButton");
                v3.vt = VT_BSTR; v3.bstrVal = SysAllocString(L"SearchButton");
                v4.vt = VT_BSTR; v4.bstrVal = SysAllocString(L"TaskViewButton");
                if (SUCCEEDED(pUia->CreatePropertyCondition(UIA_ClassNamePropertyId, v1, &pC1)) && pC1 &&
                    SUCCEEDED(pUia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v2, &pC2)) && pC2 &&
                    SUCCEEDED(pUia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v3, &pC3)) && pC3 &&
                    SUCCEEDED(pUia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v4, &pC4)) && pC4 &&
                    SUCCEEDED(pUia->CreateOrCondition(pC1, pC2, &pOr1)) && pOr1 &&
                    SUCCEEDED(pUia->CreateOrCondition(pC3, pC4, &pOr2)) && pOr2 &&
                    SUCCEEDED(pUia->CreateOrCondition(pOr1, pOr2, &pCond)) && pCond &&
                    SUCCEEDED(pTrayEl->FindAll(TreeScope_Descendants, pCond, &pArr)) && pArr) {
                    int len = 0;
                    pArr->get_Length(&len);
                    double minL = 0.0, maxR = 0.0, startLeft = 0.0;
                    int cnt = 0;
                    bool foundStart = false;
                    for (int i = 0; i < len && i < 120; ++i) {
                        IUIAutomationElement* pEl = nullptr;
                        if (SUCCEEDED(pArr->GetElement(i, &pEl)) && pEl) {
                            RECT rc{};
                            if (SUCCEEDED(pEl->get_CurrentBoundingRectangle(&rc))) {
                                if (rc.right > rc.left && rc.bottom > rc.top &&
                                    rc.top >= rcTray.top - 30 && rc.bottom <= rcTray.bottom + 30 &&
                                    rc.left >= rcTray.left - 30 && rc.right <= rcTray.right + 30) {
                                    if (cnt == 0 || rc.left < minL) minL = static_cast<double>(rc.left);
                                    if (cnt == 0 || rc.right > maxR) maxR = static_cast<double>(rc.right);
                                    ++cnt;
                                    if (!foundStart) {
                                        BSTR bstrId = nullptr;
                                        if (SUCCEEDED(pEl->get_CurrentAutomationId(&bstrId)) && bstrId) {
                                            if (wcscmp(bstrId, L"StartButton") == 0) {
                                                foundStart = true;
                                                startLeft = static_cast<double>(rc.left);
                                            }
                                        }
                                        if (bstrId) SysFreeString(bstrId);
                                    }
                                }
                            }
                            pEl->Release();
                        }
                    }
                    if (cnt > 0) {
                        if (!foundStart) {
                            minL = DMax(static_cast<double>(rcTray.left), minL - kStartBtnFallbackDip * scale);
                        }
                        outMinLeft = minL;
                        outMaxRight = maxR;
                        outHasStart = foundStart;
                        outStartLeft = startLeft;
                        ok = true;
                    }
                    // cnt == 0（连 StartButton 都未查到）视为弹窗/浮层瞬时遮蔽 UIA 树，保持 ok = false 以沿用上次合法边界缓存
                }
            }
        } catch (...) { ok = false; }
        if (pArr) pArr->Release();
        if (pCond) pCond->Release();
        if (pOr2) pOr2->Release();
        if (pOr1) pOr1->Release();
        if (pC4) pC4->Release();
        if (pC3) pC3->Release();
        if (pC2) pC2->Release();
        if (pC1) pC1->Release();
        if (pTrayEl) pTrayEl->Release();
        VariantClear(&v1);
        VariantClear(&v2);
        VariantClear(&v3);
        VariantClear(&v4);
        return ok;
    }

    static void EnsureLayoutEventHook(const std::shared_ptr<BarState>& bar, const FrameworkElement& rep);

    static bool ContainsStartButtonRecursive(const FrameworkElement& el, int depth, int maxDepth) {
        if (!el || depth > maxDepth) return false;
        try {
            std::wstring aid = Automation::AutomationProperties::GetAutomationId(el).c_str();
            if (aid == L"StartButton") return true;
        } catch (...) {}
        if (depth >= maxDepth) return false;
        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(el); } catch (...) { return false; }
        for (int i = 0; i < n && i < 24; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(el, i).try_as<FrameworkElement>();
                if (ch && ContainsStartButtonRecursive(ch, depth + 1, maxDepth)) return true;
            } catch (...) {}
        }
        return false;
    }

    static FrameworkElement FindStartDirectChild(const FrameworkElement& rep) {
        if (!rep) return nullptr;
        int n = 0;
        try { n = Media::VisualTreeHelper::GetChildrenCount(rep); } catch (...) { return nullptr; }
        for (int i = 0; i < n && i < 80; ++i) {
            try {
                auto ch = Media::VisualTreeHelper::GetChild(rep, i).try_as<FrameworkElement>();
                if (ch && ContainsStartButtonRecursive(ch, 0, 4)) return ch;
            } catch (...) {}
        }
        return nullptr;
    }

    static void StopLeftCompositionAnim(const std::shared_ptr<BarState>& bar, const FrameworkElement& rep) {
        if (!bar) return;
        HWND hMsg = reinterpret_cast<HWND>(bar->hMsgWndAtomic.load());
        if (hMsg && IsWindow(hMsg)) {
            KillTimer(hMsg, kLeftSwapTimerId);
            std::lock_guard<std::mutex> lk(g_leftSwapMtx);
            g_leftSwapMap.erase(hMsg);
        }
        ++bar->leftSwapGen;
        bar->leftAnimActive = false;
        bar->leftAnimForEnter = false;
        bar->leftAnimActiveAtomic.store(false);
        if (rep) {
            try {
                auto repVis = Hosting::ElementCompositionPreview::GetElementVisual(rep);
                if (repVis) {
                    repVis.StopAnimation(L"Translation.X");
                    repVis.Properties().InsertVector3(L"Translation", {0.0f, 0.0f, 0.0f});
                    repVis.Clip(nullptr);
                }
            } catch (...) {}
        }
    }

    static void StartLeftCompositionLockstep(const std::shared_ptr<BarState>& bar, const FrameworkElement& rep,
        double startLocalDip, double endLocalDip, double maxShiftDip, double rightLimitLocalDip,
        LONG lockScreenX, bool forEnter) {
        if (!bar || !rep) return;
        StopLeftCompositionAnim(bar, rep);

        FrameworkElement startChild = FindStartDirectChild(rep);
        if (!startChild) {
            if (forEnter) {
                try {
                    Media::TranslateTransform tt;
                    tt.X(maxShiftDip);
                    rep.RenderTransform(tt);
                    bar->lastAppliedLeftShiftDip = maxShiftDip;
                } catch (...) {}
            } else {
                try { rep.ClearValue(UIElement::RenderTransformProperty()); } catch (...) {}
                bar->lastAppliedLeftShiftDip = -1.0;
            }
            return;
        }

        double rawDenom = forEnter ? (startLocalDip - endLocalDip) : 0.0;
        if (forEnter && rawDenom < 1.0) {
            try {
                Media::TranslateTransform tt;
                tt.X(maxShiftDip);
                rep.RenderTransform(tt);
                bar->lastAppliedLeftShiftDip = maxShiftDip;
            } catch (...) {}
            return;
        }

        try {
            Hosting::ElementCompositionPreview::SetIsTranslationEnabled(rep, true);
            auto repVis = Hosting::ElementCompositionPreview::GetElementVisual(rep);
            auto startVis = Hosting::ElementCompositionPreview::GetElementVisual(startChild);
            auto compositor = repVis ? repVis.Compositor() : nullptr;
            if (!repVis || !startVis || !compositor) throw winrt::hresult_error(E_FAIL);

            winrt::Windows::Foundation::Numerics::float3 tmp{};
            bool hasStartTrans = (startVis.Properties().TryGetVector3(L"Translation", tmp)
                == winrt::Windows::UI::Composition::CompositionGetValueStatus::Succeeded);
            const wchar_t* startPosExpr = hasStartTrans
                ? L"(startVis.Offset.X + startVis.Translation.X)"
                : L"startVis.Offset.X";
            // 入场用比例映射保证 420ms 时精确抵达到 maxShift；退场用无除法的锁锚夹紧表达式，避免 ClearValue(Margin) 首帧跳变叠加产生向右过冲
            std::wstring exprText = forEnter
                ? (std::wstring(L"Clamp(maxShift * (startLocal - ") + startPosExpr + L") / denom, 0.0, maxShift)")
                : (std::wstring(L"Clamp(lockLocal - ") + startPosExpr + L", 0.0, maxShift)");
            auto expr = compositor.CreateExpressionAnimation(exprText);
            expr.SetReferenceParameter(L"startVis", startVis);
            if (forEnter) {
                expr.SetScalarParameter(L"startLocal", static_cast<float>(startLocalDip));
                expr.SetScalarParameter(L"denom", static_cast<float>(rawDenom));
            } else {
                expr.SetScalarParameter(L"lockLocal", static_cast<float>(startLocalDip));
            }
            expr.SetScalarParameter(L"maxShift", static_cast<float>(maxShiftDip));
            repVis.StartAnimation(L"Translation.X", expr);

            if (rightLimitLocalDip > 0.0) {
                auto clip = compositor.CreateInsetClip();
                auto clipExpr = compositor.CreateExpressionAnimation(
                    L"Max(0.0, repVis.Offset.X + repVis.Translation.X + repVis.Size.X - rightLimit)");
                clipExpr.SetReferenceParameter(L"repVis", repVis);
                clipExpr.SetScalarParameter(L"rightLimit", static_cast<float>(rightLimitLocalDip));
                clip.StartAnimation(L"RightInset", clipExpr);
                repVis.Clip(clip);
            }

            bar->leftAnimActive = true;
            bar->leftAnimForEnter = forEnter;
            bar->leftPendingShiftDip = maxShiftDip;
            bar->leftAnimLockScreenX.store(lockScreenX);
            bar->leftAnimActiveAtomic.store(true);
            ++bar->leftSwapGen;

            HWND hMsg = reinterpret_cast<HWND>(bar->hMsgWndAtomic.load());
            if (hMsg && IsWindow(hMsg)) {
                {
                    std::lock_guard<std::mutex> lk(g_leftSwapMtx);
                    g_leftSwapMap[hMsg] = bar;
                }
                SetTimer(hMsg, kLeftSwapTimerId, kLeftSwapDelayMs, nullptr);
            }
        } catch (...) {
            StopLeftCompositionAnim(bar, rep);
            if (forEnter) {
                try {
                    Media::TranslateTransform tt;
                    tt.X(maxShiftDip);
                    rep.RenderTransform(tt);
                    bar->lastAppliedLeftShiftDip = maxShiftDip;
                } catch (...) {}
            } else {
                try { rep.ClearValue(UIElement::RenderTransformProperty()); } catch (...) {}
                bar->lastAppliedLeftShiftDip = -1.0;
            }
        }
    }

    static void OnLeftSwapTimer(HWND hMsg) {
        KillTimer(hMsg, kLeftSwapTimerId);
        std::shared_ptr<BarState> bar;
        {
            std::lock_guard<std::mutex> lk(g_leftSwapMtx);
            auto it = g_leftSwapMap.find(hMsg);
            if (it != g_leftSwapMap.end()) {
                bar = it->second.lock();
                g_leftSwapMap.erase(it);
            }
        }
        if (!bar || !bar->leftAnimActive || !bar->evRep || !*(bar->evRep)) return;
        FrameworkElement rep = *(bar->evRep);
        bool wasEnter = bar->leftAnimForEnter;
        double pendingShift = bar->leftPendingShiftDip;
        bar->leftAnimActive = false;
        bar->leftAnimForEnter = false;
        bar->leftAnimActiveAtomic.store(false);
        try {
            auto repVis = Hosting::ElementCompositionPreview::GetElementVisual(rep);
            if (repVis) {
                repVis.StopAnimation(L"Translation.X");
                repVis.Properties().InsertVector3(L"Translation", {0.0f, 0.0f, 0.0f});
                repVis.Clip(nullptr);
            }
        } catch (...) {}
        if (wasEnter && bar->useMarginReserve && bar->lastAppliedMode == 1) {
            try {
                Media::TranslateTransform tt;
                tt.X(pendingShift);
                rep.RenderTransform(tt);
                bar->lastAppliedLeftShiftDip = pendingShift;
            } catch (...) {}
        }
        bar->layoutDirty.store(true);
        WakeWorker();
    }

    // mode: 0 = 右侧保护（TM 在右侧，或无 TM 屏保护本屏托盘），1 = 左侧保护（TM 停靠在任务栏左侧）
    static void ApplyFixedLayoutCore(const std::shared_ptr<BarState>& bar, const FrameworkElement& frame, const FrameworkElement& rep,
        double targetBoundaryPx, double sysLeftPx, double scale, int mode, bool centerAligned) {
        if (!bar || !rep) return;
        RECT rcTray{};
        if (!GetWindowRect(bar->hTray, &rcTray)) return;

        //   1. 首次绑定：ClearValue 还原纯原生并记录原生 Margin（仅一次，不遍历视觉树）
        if (!bar->cleanedNativeOnce.load()) {
            StopLeftCompositionAnim(bar, rep);
            try { rep.ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
            try { rep.ClearValue(FrameworkElement::HorizontalAlignmentProperty()); } catch (...) {}
            try { rep.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
            try { rep.ClearValue(UIElement::RenderTransformProperty()); } catch (...) {}
            std::vector<FrameworkElement> allBtns;
            try { CollectAppButtons(frame, allBtns, 0, false); } catch (...) {}
            for (auto& b : allBtns) {
                try { b.ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
            }
            try { bar->origMargin = rep.Margin(); } catch (...) { bar->origMargin = Thickness{0, 0, 0, 0}; }
            bar->lastAppliedMarginRightDip = -1.0;
            bar->lastAppliedMarginLeftDip = -1.0;
            bar->lastAppliedLeftShiftDip = -1.0;
            bar->observedNativeRightGapPx = 0.0;
            bar->appliedReclaimDip = 0.0;
            bar->lastGeomTrayLeftPx = static_cast<double>(rcTray.left);
            bar->lastGeomTrayRightPx = static_cast<double>(rcTray.right);
            bar->lastGeomScale = scale;
            bar->marginReserveEnterTick = 0;
            bar->exitClearSinceTick = 0;
            bar->exitConfirmPending.store(false);
            bar->useMarginReserve = false;
            bar->lastAppliedMode = -1;
            bar->cleanedNativeOnce.store(true);
            EnsureLayoutEventHook(bar, rep);
        }

        double trayLeftPx = static_cast<double>(rcTray.left);
        double trayRightPx = static_cast<double>(rcTray.right);
        if (bar->lastGeomTrayLeftPx != trayLeftPx || bar->lastGeomTrayRightPx != trayRightPx ||
            std::abs(bar->lastGeomScale - scale) > 0.05) {
            bar->observedNativeRightGapPx = 0.0;
            bar->lastGeomTrayLeftPx = trayLeftPx;
            bar->lastGeomTrayRightPx = trayRightPx;
            bar->lastGeomScale = scale;
        }

        //   1.5 模式切换（右停靠 <-> 左停靠）：先停止锁步动画并 ClearValue 清掉旧 Margin/RenderTransform，避免残留
        if (bar->lastAppliedMode != -1 && bar->lastAppliedMode != mode) {
            StopLeftCompositionAnim(bar, rep);
            try { rep.ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
            try { rep.ClearValue(UIElement::RenderTransformProperty()); } catch (...) {}
            bar->useMarginReserve = false;
            bar->marginReserveEnterTick = 0;
            bar->exitClearSinceTick = 0;
            bar->exitConfirmPending.store(false);
            bar->appliedReclaimDip = 0.0;
            bar->lastAppliedMarginLeftDip = -1.0;
            bar->lastAppliedMarginRightDip = -1.0;
            bar->lastAppliedLeftShiftDip = -1.0;
        }
        bar->lastAppliedMode = mode;

        //   2. 统一 DIP 缩放计算原生内部右侧系统预留量 R_true_px（主屏与副屏分开兜底宽，避免副屏误用主屏宽兜底）
        bool isPrimaryTray = (bar->hTray == FindWindowW(L"Shell_TrayWnd", nullptr));
        double fallbackTrayDip = isPrimaryTray ? kSysTrayFallbackDip : kSecondaryTrayFallbackDip;
        double sysLeftEff = (sysLeftPx > trayLeftPx + 50.0)
            ? sysLeftPx : (trayRightPx - fallbackTrayDip * scale);
        double trayZoneW_px = DMax(0.0, trayRightPx - sysLeftEff);

        // 只读 worker 后台线程查好的原子缓存，UI 线程绝不直接调用 UIA
        double minAppLeft = bar->evMinAppLeftPx.load();
        double maxAppRight = bar->evMaxAppRightPx.load();
        bool hasBounds = bar->evBoundsValid.load();

        // 在纯原生态（未施加任何 Margin/RenderTransform）且按钮群确实被右侧系统托盘向左挤偏时，实测原生右侧留白（主屏约 57.5 DIP，副屏约 61.5 DIP）
        if (centerAligned && !bar->useMarginReserve && !bar->leftAnimActive &&
            bar->lastAppliedMarginRightDip < 0.0 && bar->lastAppliedLeftShiftDip < 0.0 && hasBounds) {
            double trayCenterPx = 0.5 * (trayLeftPx + trayRightPx);
            double groupCenterPx = 0.5 * (minAppLeft + maxAppRight);
            double gapPx = sysLeftEff - maxAppRight;
            if (maxAppRight > trayCenterPx + 100.0 * scale &&
                groupCenterPx < trayCenterPx - 20.0 * scale &&
                gapPx >= 10.0 * scale && gapPx <= 68.0 * scale) {
                bar->observedNativeRightGapPx = gapPx;
            }
        }

        double nativeRightGapPx = (bar->observedNativeRightGapPx > 0.0)
            ? bar->observedNativeRightGapPx : (kSysExtraDip * scale);
        double R_true_px = DMax(kMinSysZoneDip * scale, trayZoneW_px + nativeRightGapPx);
        double R_native_px = sysLeftEff - nativeRightGapPx;

        //   3. 统一双态排布策略（永不修改 HorizontalAlignment）：
        //      - mode == 1（左停靠 TM）：未满溢纯原生居中（ΔX=0）；满溢时按实测原生右侧留白回收多余空当，
        //        写 Margin.Right=+mRightAddDip + GPU ExpressionAnimation 锁步抵消 + 420ms 后原子切给 RenderTransform 接管点击命中；
        //      - mode == 0（右保护）：未满溢纯原生居中（ΔX=0），满溢时单边 Margin.Right。
        if (mode == 1) {
            try {
                double curMaxW = rep.MaxWidth();
                if (!std::isinf(curMaxW)) rep.ClearValue(FrameworkElement::MaxWidthProperty());
            } catch (...) {}

            // 动画播放期间不抢跑入场/退场切换，等 420ms 定时器落稳后再由 WakeWorker 复核
            if (bar->leftAnimActive) {
                bar->applied.store(true);
                return;
            }

            double maxSafeLeftPx = DMax(0.0, (trayRightPx - trayLeftPx) - R_true_px - 80.0 * scale);
            double mLeftFullPx = DMin(DMax(0.0, targetBoundaryPx - trayLeftPx), maxSafeLeftPx);
            double mLeftShiftDip = mLeftFullPx / scale;
            double reclaimPx = DMax(0.0, DMin(nativeRightGapPx - kRightTrayGapDip * scale, DMin(mLeftFullPx, 65.0 * scale)));
            double mRightAddPx = DMax(0.0, mLeftFullPx - reclaimPx);
            double mRightAddDip = mRightAddPx / scale;
            double mRightForLeftModeDip = bar->origMargin.Right + mRightAddDip;

            // 局部坐标（相对本任务栏 trayLeftPx），兼容主副屏多显示器布局
            double rightLimitLocalDip = (sysLeftEff - trayLeftPx - 6.0 * scale) / scale;
            if (hasBounds) {
                double trayCenterPx = 0.5 * (trayLeftPx + trayRightPx);
                double groupWidthPx = DMax(0.0, maxAppRight - minAppLeft);
                double nativeRightCeilPx = DMin(R_native_px, sysLeftEff - kRightTrayGapDip * scale);
                double predictedNativeLeftPx = DMin(trayCenterPx - 0.5 * groupWidthPx, nativeRightCeilPx - groupWidthPx);

                if (!bar->useMarginReserve) {
                    if (groupWidthPx > 0.5 && minAppLeft <= targetBoundaryPx + kLeftEnterSlackDip * scale && mLeftFullPx > 0.5) {
                        bar->useMarginReserve = true;
                        bar->marginReserveEnterTick = GetTickCount64();
                        bar->exitClearSinceTick = 0;
                        bar->exitConfirmPending.store(false);
                        bar->appliedReclaimDip = reclaimPx / scale;
                        try {
                            rep.Margin(Thickness(bar->origMargin.Left, bar->origMargin.Top, mRightForLeftModeDip, bar->origMargin.Bottom));
                            bar->lastAppliedMarginRightDip = mRightForLeftModeDip;
                            rep.ClearValue(UIElement::RenderTransformProperty());
                            bar->lastAppliedLeftShiftDip = -1.0;
                        } catch (...) {}
                        double startLocalDip = (minAppLeft - trayLeftPx) / scale;
                        double endLocalDip = DMax(0.0, startLocalDip - mRightAddDip);
                        LONG lockX = static_cast<LONG>(std::llround(targetBoundaryPx));
                        StartLeftCompositionLockstep(bar, rep, startLocalDip, endLocalDip, mLeftShiftDip, rightLimitLocalDip, lockX, true);
                    }
                } else {
                    bool emptyExit = (groupWidthPx <= 0.5);
                    ULONGLONG nowT = GetTickCount64();
                    bool dwellOk = (nowT - bar->marginReserveEnterTick >= 600);
                    bool leftClear = (minAppLeft > targetBoundaryPx + kExitHystDip * scale + reclaimPx);
                    bool nativeWillBeClear = (predictedNativeLeftPx > targetBoundaryPx + kExitHystDip * scale);
                    bool wantExit = emptyExit || (dwellOk && leftClear && nativeWillBeClear);

                    bool doExit = false;
                    if (!wantExit) {
                        bar->exitClearSinceTick = 0;
                        bar->exitConfirmPending.store(false);
                    } else if (emptyExit) {
                        doExit = true;
                    } else if (bar->exitClearSinceTick == 0) {
                        bar->exitClearSinceTick = nowT;
                        bar->exitConfirmPending.store(true);
                    } else if (nowT - bar->exitClearSinceTick < kExitConfirmMs) {
                        bar->exitConfirmPending.store(true);
                    } else {
                        doExit = true;
                    }

                    if (doExit) {
                        double oldShiftDip = (bar->lastAppliedLeftShiftDip > 0.5) ? bar->lastAppliedLeftShiftDip : 0.0;
                        bar->exitClearSinceTick = 0;
                        bar->exitConfirmPending.store(false);
                        bar->useMarginReserve = false;
                        bar->marginReserveEnterTick = 0;
                        bar->appliedReclaimDip = 0.0;
                        if (!emptyExit && oldShiftDip > 0.5) {
                            double lockLocalDip = (minAppLeft - trayLeftPx) / scale;
                            LONG lockX = static_cast<LONG>(std::llround(minAppLeft));
                            try {
                                rep.ClearValue(FrameworkElement::MarginProperty());
                                rep.ClearValue(UIElement::RenderTransformProperty());
                            } catch (...) {}
                            bar->lastAppliedMarginRightDip = -1.0;
                            bar->lastAppliedLeftShiftDip = -1.0;
                            StartLeftCompositionLockstep(bar, rep, lockLocalDip, 0.0, oldShiftDip, rightLimitLocalDip, lockX, false);
                        } else {
                            StopLeftCompositionAnim(bar, rep);
                            try {
                                rep.ClearValue(FrameworkElement::MarginProperty());
                                rep.ClearValue(UIElement::RenderTransformProperty());
                            } catch (...) {}
                            bar->lastAppliedMarginRightDip = -1.0;
                            bar->lastAppliedLeftShiftDip = -1.0;
                        }
                    } else if (!wantExit && (bar->lastAppliedMarginRightDip < 0.0 ||
                               std::abs(mRightForLeftModeDip - bar->lastAppliedMarginRightDip) > 1.5 ||
                               std::abs(mLeftShiftDip - bar->lastAppliedLeftShiftDip) > 1.5)) {
                        bar->appliedReclaimDip = reclaimPx / scale;
                        try {
                            rep.Margin(Thickness(bar->origMargin.Left, bar->origMargin.Top, mRightForLeftModeDip, bar->origMargin.Bottom));
                            bar->lastAppliedMarginRightDip = mRightForLeftModeDip;
                            Media::TranslateTransform tt;
                            tt.X(mLeftShiftDip);
                            rep.RenderTransform(tt);
                            bar->lastAppliedLeftShiftDip = mLeftShiftDip;
                        } catch (...) {}
                    }
                }
            }
            bar->applied.store(true);
            return;
        }

        double mRightTargetDip = bar->origMargin.Right;
        if (hasBounds) {
            // 右侧保护（默认，含无 TM 屏保护本屏托盘）：红线 targetBoundaryPx 为保护左边界
            double mRightAddPx = DMax(0.0, R_native_px - targetBoundaryPx);
            mRightTargetDip = bar->origMargin.Right + mRightAddPx / scale;
            if (!bar->useMarginReserve) {
                if (mRightAddPx > 0.5 && maxAppRight >= targetBoundaryPx - kEnterSlackDip * scale) {
                    bar->useMarginReserve = true;
                }
            } else if (mRightAddPx <= 0.5) {
                bar->useMarginReserve = false;
            } else if (centerAligned) {
                // 居中系统任务栏：纳入「开始」按钮后紧凑态左缘贴近 0 DIP，取 20 DIP；未匹配到开始按钮时退回 60 DIP 兜底
                bool hasStart = bar->evHasStartBtn.load();
                double nonCompactThreshDip = hasStart ? kNonCompactMinLeftDip : kNonCompactMinLeftFallbackDip;
                double minLeftNotCompactPx = trayLeftPx + nonCompactThreshDip * scale;
                bool notCompactSpread = (minAppLeft > minLeftNotCompactPx);
                double trayCenterPx = 0.5 * (trayLeftPx + trayRightPx);
                double groupWidthPx = DMax(0.0, maxAppRight - minAppLeft);
                double predictedNativeRightPx = trayCenterPx + 0.5 * groupWidthPx;
                bool nativeWillBeClear = (predictedNativeRightPx < targetBoundaryPx - kNativeExitBufferDip * scale);
                if (notCompactSpread && maxAppRight < targetBoundaryPx - kExitHystDip * scale && nativeWillBeClear) {
                    bar->useMarginReserve = false;
                }
            } else {
                // 系统任务栏居左：StartButton 恒贴左侧 0，不再要求 notCompactSpread，仅按迟滞带宽回退
                if (maxAppRight < targetBoundaryPx - kExitHystDip * scale) {
                    bar->useMarginReserve = false;
                }
            }
        }

        //   4. 幂等写入（mode == 0）：MaxWidth 永远保持 ClearValue；Margin 仅在状态或目标值变化时写一次，动画 100% 交给原生
        try {
            double curMaxW = rep.MaxWidth();
            if (!std::isinf(curMaxW)) {
                rep.ClearValue(FrameworkElement::MaxWidthProperty());
            }
        } catch (...) {}

        try {
            if (bar->useMarginReserve) {
                double curR = mRightTargetDip;
                try { curR = rep.Margin().Right; } catch (...) {}
                if (bar->lastAppliedMarginRightDip < 0.0 || std::abs(curR - mRightTargetDip) > 0.25) {
                    rep.Margin(Thickness(bar->origMargin.Left, bar->origMargin.Top, mRightTargetDip, bar->origMargin.Bottom));
                }
                bar->lastAppliedMarginRightDip = mRightTargetDip;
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
        bool centerAligned = true;

        ApplyTask(std::shared_ptr<BarState> b, std::shared_ptr<FrameworkElement> f, std::shared_ptr<FrameworkElement> r,
            double targetPx, double sysLeft, double sc, int m, bool aligned)
            : bar(std::move(b)), frame(std::move(f)), rep(std::move(r)), targetBoundaryPx(targetPx), sysLeftPx(sysLeft), scale(sc), mode(m), centerAligned(aligned) {}

        void Run() override {
            if (!bar) return;
            InFlightGuard guard(bar->applyInFlight);
            if (!frame || !rep) {
                bar->frameDead.store(true);
                return;
            }
            try {
                if (!frame->IsLoaded() || !rep->IsLoaded()) {
                    bar->applied.store(false);
                    bar->cleanedNativeOnce.store(false);
                    bar->frameDead.store(true);
                    return;
                }
                (void)frame->ActualWidth();
                (void)rep->ActualWidth();
            } catch (...) {
                bar->applied.store(false);
                bar->cleanedNativeOnce.store(false);
                bar->frameDead.store(true);
                return;
            }
            try {
                ApplyFixedLayoutCore(bar, *frame, *rep, targetBoundaryPx, sysLeftPx, scale, mode, centerAligned);
            } catch (...) {
                bar->applied.store(false);
                bar->frameDead.store(true);
            }
        }
    };

    // LayoutUpdated 事件回调：仅置位 layoutDirty 并按去抖节流唤醒 worker；由 worker 先查 UIA 拿到最新边界再投递 ApplyTask
    static void EnsureLayoutEventHook(const std::shared_ptr<BarState>& bar, const FrameworkElement& rep) {
        if (!bar || !rep || bar->eventHookActive.load()) return;
        try {
            std::weak_ptr<BarState> weakBar = bar;
            bar->evRep = bar->rep;
            auto handler = winrt::Windows::Foundation::EventHandler<winrt::Windows::Foundation::IInspectable>(
                [weakBar](winrt::Windows::Foundation::IInspectable const&, winrt::Windows::Foundation::IInspectable const&) {
                    auto sb = weakBar.lock();
                    if (!sb || !sb->eventHookActive.load()) return;
                    sb->layoutDirty.store(true);
                    ULONGLONG nowT = GetTickCount64();
                    ULONGLONG lastT = sb->lastLayoutWakeTick.load();
                    if (lastT == 0 || nowT - lastT >= kEventThrottleMs) {
                        if (sb->lastLayoutWakeTick.compare_exchange_strong(lastT, nowT)) {
                            WakeWorker();
                        }
                    }
                });
            bar->layoutUpdatedToken = rep.LayoutUpdated(handler);
            bar->eventHookActive.store(true);
        } catch (...) {
            bar->eventHookActive.store(false);
        }
    }

    // 仅在 UI 线程调用：关闭并释放原生 XAML ToolTip Popup
    static void CloseNativeToolTipOnUiThread(const std::shared_ptr<BarState>& bar) {
        if (!bar) return;
        ++bar->nativeTipAnimGen;
        bar->nativeTipClosing = false;
        if (bar->nativeTipPopup && *(bar->nativeTipPopup)) {
            if (bar->nativeTipOpenedToken.value != 0) {
                try { bar->nativeTipPopup->Opened(bar->nativeTipOpenedToken); } catch (...) {}
                bar->nativeTipOpenedToken = winrt::event_token{};
            }
            try { bar->nativeTipPopup->IsOpen(false); } catch (...) {}
            try { bar->nativeTipPopup->Child(nullptr); } catch (...) {}
        }
        bar->nativeTipPopup = nullptr;
        bar->nativeTipPopupHwnd = nullptr;
        bar->nativeTipExpectedCenterX = 0;
        bar->nativeTipExpectedBottomY = 0;
        bar->nativeTipBorder = nullptr;
        bar->nativeTipNoiseLayer = nullptr;
        bar->nativeTipNoiseBmp = nullptr;
        bar->nativeTipNoiseScale = nullptr;
        bar->nativeTipText = nullptr;
        bar->lastNativeTipTheme = ElementTheme::Default;
        bar->nativeTipOpen = false;
        bar->nativeTipOpenAtomic.store(false);
        bar->lastNativeTipText.clear();
        bar->lastNativeTipAnchor = RECT{};
    }

    static ElementTheme ResolveNativeTipTheme(const FrameworkElement& frame) {
        ElementTheme theme = ElementTheme::Default;
        try { theme = frame.ActualTheme(); } catch (...) {}
        if (theme == ElementTheme::Default) {
            try {
                theme = (Application::Current().RequestedTheme() == ApplicationTheme::Light)
                    ? ElementTheme::Light : ElementTheme::Dark;
            } catch (...) {
                theme = ElementTheme::Dark;
            }
        }
        return theme;
    }

    struct __declspec(uuid("905a0fef-bc53-11df-8c49-001e4fc686da")) IBufferByteAccessLocal : ::IUnknown {
        virtual HRESULT STDMETHODCALLTYPE Buffer(uint8_t** value) = 0;
    };

    static std::shared_ptr<Media::Imaging::WriteableBitmap> CreateAcrylicNoiseBitmap(int w = 960, int h = 640) {
        try {
            Media::Imaging::WriteableBitmap bmp(w, h);
            auto buf = bmp.PixelBuffer();
            if (!buf) return nullptr;
            auto access = buf.try_as<IBufferByteAccessLocal>();
            if (!access) return nullptr;
            uint8_t* px = nullptr;
            if (FAILED(access->Buffer(&px)) || !px) return nullptr;

            uint32_t s = 0x9E3779B9u;
            auto nextU = [&s]() -> double {
                s ^= s << 13;
                s ^= s >> 17;
                s ^= s << 5;
                return static_cast<double>(s) / 4294967296.0;
            };

            const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
            for (size_t i = 0; i < count; ++i) {
                double g = (nextU() + nextU() + nextU() - 1.5) * 92.0; // Irwin-Hall σ ≈ 46 -> @0.024 opacity σ ≈ 1.10
                int v = static_cast<int>(std::llround(128.0 + g));
                if (v < 0) v = 0;
                else if (v > 255) v = 255;
                uint8_t b = static_cast<uint8_t>(v);
                size_t off = i * 4;
                px[off + 0] = b;
                px[off + 1] = b;
                px[off + 2] = b;
                px[off + 3] = 255;
            }
            bmp.Invalidate();
            return std::make_shared<Media::Imaging::WriteableBitmap>(bmp);
        } catch (...) {
            return nullptr;
        }
    }

    // ---------------- Win11 HostBackdrop Acrylic Composition Effect Interop (零额外链接库) ----------------
    constexpr GUID kClsidD2D1GaussianBlur = {0x1feb6d69, 0x2fe6, 0x4ac9, {0x8c, 0x58, 0x1d, 0x7f, 0x93, 0xe7, 0xa6, 0xa5}};
    constexpr GUID kClsidD2D1Saturation   = {0x5cb2d9cf, 0x327d, 0x459f, {0xa0, 0xce, 0x40, 0xc0, 0xb2, 0x08, 0x6b, 0xf7}};
    constexpr GUID kClsidD2D1Composite    = {0x48fc9f51, 0xf6ac, 0x48f1, {0x8b, 0x58, 0x3b, 0x28, 0xac, 0x46, 0xf7, 0x6d}};

    enum GraphicsEffectPropMappingLocal : int { GEPM_Unknown = 0, GEPM_Direct = 1 };

    struct __declspec(uuid("2FC57384-A068-44D7-A331-30982FCF7177")) IGraphicsEffectD2D1InteropLocal : ::IUnknown {
        virtual HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) = 0;
        virtual HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR name, UINT* index, GraphicsEffectPropMappingLocal* mapping) = 0;
        virtual HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) = 0;
        virtual HRESULT STDMETHODCALLTYPE GetProperty(UINT index, void** value) = 0;
        virtual HRESULT STDMETHODCALLTYPE GetSource(UINT index, void** source) = 0;
        virtual HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) = 0;
    };

    struct D2D1EffectNode : winrt::implements<
        D2D1EffectNode,
        winrt::Windows::Graphics::Effects::IGraphicsEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource,
        IGraphicsEffectD2D1InteropLocal> {
        GUID effectId{};
        winrt::hstring effectName;
        std::vector<winrt::Windows::Foundation::IPropertyValue> props;
        std::vector<winrt::Windows::Graphics::Effects::IGraphicsEffectSource> sources;

        D2D1EffectNode(GUID id, std::wstring name,
            std::vector<winrt::Windows::Foundation::IPropertyValue> p,
            std::vector<winrt::Windows::Graphics::Effects::IGraphicsEffectSource> s)
            : effectId(id), effectName(name), props(std::move(p)), sources(std::move(s)) {}

        winrt::hstring Name() const { return effectName; }
        void Name(winrt::hstring const& n) { effectName = n; }

        HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) override {
            if (!id) return E_POINTER;
            *id = effectId;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR, UINT*, GraphicsEffectPropMappingLocal*) override {
            return E_INVALIDARG;
        }
        HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) override {
            if (!count) return E_POINTER;
            *count = static_cast<UINT>(props.size());
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetProperty(UINT index, void** value) override {
            if (!value) return E_POINTER;
            if (index >= props.size()) return E_INVALIDARG;
            winrt::Windows::Foundation::IPropertyValue pv = props[index];
            *value = winrt::detach_abi(pv);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetSource(UINT index, void** source) override {
            if (!source) return E_POINTER;
            if (index >= sources.size()) return E_INVALIDARG;
            winrt::Windows::Graphics::Effects::IGraphicsEffectSource s = sources[index];
            *source = winrt::detach_abi(s);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) override {
            if (!count) return E_POINTER;
            *count = static_cast<UINT>(sources.size());
            return S_OK;
        }
    };

    // 始终保持实时模糊的 HostBackdrop Acrylic 画刷（绕过 UWP AcrylicBrush 在非激活任务栏窗口下退化为纯灰的限制）
    struct HostAcrylicBrush : Media::XamlCompositionBrushBaseT<HostAcrylicBrush> {
        winrt::Windows::UI::Composition::Compositor compositor{ nullptr };
        bool isLight = false;

        HostAcrylicBrush(winrt::Windows::UI::Composition::Compositor c, bool light)
            : compositor(std::move(c)), isLight(light) {
            FallbackColor(light
                ? winrt::Windows::UI::Color{255, 249, 249, 249}
                : winrt::Windows::UI::Color{255, 44, 44, 44});
        }

        void OnConnected() {
            if (CompositionBrush() || !compositor) return;
            try {
                using PV = winrt::Windows::Foundation::PropertyValue;
                using SrcParam = winrt::Windows::UI::Composition::CompositionEffectSourceParameter;
                using IPropVal = winrt::Windows::Foundation::IPropertyValue;
                using ISrc = winrt::Windows::Graphics::Effects::IGraphicsEffectSource;
                using IEffect = winrt::Windows::Graphics::Effects::IGraphicsEffect;

                auto blur = winrt::make_self<D2D1EffectNode>(
                    kClsidD2D1GaussianBlur, L"BackdropBlur",
                    std::vector<IPropVal>{
                        PV::CreateSingle(14.0f).as<IPropVal>(),  // 14 DIP (28px @ 200% DPI): crisp frosted bokeh without washing out
                        PV::CreateUInt32(1u).as<IPropVal>(),     // D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED
                        PV::CreateUInt32(1u).as<IPropVal>()      // D2D1_BORDER_MODE_HARD
                    },
                    std::vector<ISrc>{ SrcParam(L"backdrop") });

                auto sat = winrt::make_self<D2D1EffectNode>(
                    kClsidD2D1Saturation, L"BackdropSaturation",
                    std::vector<IPropVal>{
                        PV::CreateSingle(1.35f).as<IPropVal>()   // D2D1_SATURATION_PROP_SATURATION: Win11 Acrylic chroma lift
                    },
                    std::vector<ISrc>{ blur.as<ISrc>() });

                auto comp = winrt::make_self<D2D1EffectNode>(
                    kClsidD2D1Composite, L"TintComposite",
                    std::vector<IPropVal>{
                        PV::CreateUInt32(0u).as<IPropVal>()      // D2D1_COMPOSITE_MODE_SOURCE_OVER
                    },
                    std::vector<ISrc>{ sat.as<ISrc>(), SrcParam(L"tintColor") });

                auto factory = compositor.CreateEffectFactory(comp.as<IEffect>());
                auto brush = factory.CreateBrush();
                brush.SetSourceParameter(L"backdrop", compositor.CreateHostBackdropBrush());

                auto tintCol = isLight
                    ? winrt::Windows::UI::Color{194, 248, 248, 248}
                    : winrt::Windows::UI::Color{184, 56, 56, 56};
                brush.SetSourceParameter(L"tintColor", compositor.CreateColorBrush(tintCol));

                CompositionBrush(brush);
            } catch (...) {}
        }

        void OnDisconnected() {
            try {
                if (auto cb = CompositionBrush()) {
                    CompositionBrush(nullptr);
                    cb.Close();
                }
            } catch (...) {}
        }
    };

    static void ApplyNativeTipTheme(const FrameworkElement& frame, Controls::Border& border, Controls::Border& noiseLayer, Controls::TextBlock& tb, ElementTheme theme) {
        bool isLight = (theme == ElementTheme::Light);
        try { border.RequestedTheme(theme); } catch (...) {}

        auto tryRes = [](const wchar_t* key) -> winrt::Windows::Foundation::IInspectable {
            try {
                auto app = Application::Current();
                if (!app) return nullptr;
                auto res = app.Resources();
                if (!res) return nullptr;
                return res.TryLookup(winrt::box_value(winrt::hstring(key)));
            } catch (...) {
                return nullptr;
            }
        };

        // Background: 优先使用始终激活的 Composition HostBackdrop Acrylic 画刷；失败时退回 explorer 资源画刷
        Media::Brush bgBrush{ nullptr };
        try {
            auto vis = Hosting::ElementCompositionPreview::GetElementVisual(frame);
            if (vis) {
                if (auto compositor = vis.Compositor()) {
                    auto hostAcrylic = winrt::make_self<HostAcrylicBrush>(compositor, isLight);
                    bgBrush = hostAcrylic.as<Media::Brush>();
                }
            }
        } catch (...) {}

        if (!bgBrush) {
            if (auto obj = tryRes(L"AcrylicBackgroundFillColorDefaultBrush")) {
                bgBrush = obj.try_as<Media::Brush>();
            }
        }
        if (!bgBrush) {
            bgBrush = Media::SolidColorBrush(isLight
                ? winrt::Windows::UI::Color{255, 249, 249, 249}
                : winrt::Windows::UI::Color{255, 44, 44, 44});
        }
        try { border.Background(bgBrush); } catch (...) {}

        // BorderBrush: 优先 WinUI SurfaceStrokeColorFlyoutBrush，兜底极细半透明玻璃描边
        Media::Brush borderBrush{ nullptr };
        if (auto obj = tryRes(L"SurfaceStrokeColorFlyoutBrush")) {
            borderBrush = obj.try_as<Media::Brush>();
        }
        if (!borderBrush) {
            borderBrush = Media::SolidColorBrush(isLight
                ? winrt::Windows::UI::Color{28, 0, 0, 0}
                : winrt::Windows::UI::Color{32, 255, 255, 255});
        }
        try { border.BorderBrush(borderBrush); } catch (...) {}

        // BorderThickness
        Thickness borderThick{1.0, 1.0, 1.0, 1.0};
        if (auto obj = tryRes(L"ToolTipBorderThemeThickness")) {
            if (auto th = obj.try_as<Thickness>()) borderThick = *th;
        }
        try { border.BorderThickness(borderThick); } catch (...) {}

        // CornerRadius: 匹配 Win11 ControlCornerRadius (4.0)
        CornerRadius corner{4.0, 4.0, 4.0, 4.0};
        if (auto obj = tryRes(L"ControlCornerRadius")) {
            if (auto cr = obj.try_as<CornerRadius>()) {
                if (cr->TopLeft > 0.0) corner = *cr;
            }
        }
        try { border.CornerRadius(corner); } catch (...) {}
        try { noiseLayer.CornerRadius(corner); } catch (...) {}

        // Padding: 优先 WinUI 2.x ToolTipBorderPadding (9,6,9,8)，作用在文字 Margin 上使噪点层铺满整张卡片
        Thickness padding{9.0, 6.0, 9.0, 8.0};
        if (auto obj = tryRes(L"ToolTipBorderPadding")) {
            if (auto th = obj.try_as<Thickness>()) padding = *th;
        } else if (auto obj2 = tryRes(L"ToolTipBorderThemePadding")) {
            if (auto th = obj2.try_as<Thickness>()) padding = *th;
        }
        try { border.Padding(Thickness{0.0, 0.0, 0.0, 0.0}); } catch (...) {}
        try { tb.Margin(padding); } catch (...) {}

        // Foreground
        Media::Brush fgBrush{ nullptr };
        if (auto obj = tryRes(L"ToolTipForeground")) {
            fgBrush = obj.try_as<Media::Brush>();
        }
        if (!fgBrush) {
            if (auto obj = tryRes(L"TextFillColorPrimaryBrush")) {
                fgBrush = obj.try_as<Media::Brush>();
            }
        }
        if (!fgBrush) {
            fgBrush = Media::SolidColorBrush(isLight
                ? winrt::Windows::UI::Color{228, 0, 0, 0}
                : winrt::Windows::UI::Color{255, 255, 255, 255});
        }
        try { tb.Foreground(fgBrush); } catch (...) {}

        // FontSize / FontFamily
        double fontSize = 12.0;
        if (auto obj = tryRes(L"ToolTipContentThemeFontSize")) {
            if (auto d = obj.try_as<double>()) fontSize = *d;
        }
        try { tb.FontSize(fontSize); } catch (...) {}
        if (auto obj = tryRes(L"ContentControlThemeFontFamily")) {
            if (auto ff = obj.try_as<Media::FontFamily>()) {
                try { tb.FontFamily(ff); } catch (...) {}
            }
        }

        // ThemeShadow
        try {
            Media::ThemeShadow shadow;
            border.Shadow(shadow);
            border.Translation({0.0f, 0.0f, 16.0f});
        } catch (...) {}
    }

    struct EnumOwnedPopupCtx {
        HWND hOwner = nullptr;
        DWORD tid = 0;
        std::vector<HWND>* out = nullptr;
    };

    static BOOL CALLBACK EnumOwnedXamlPopupsProc(HWND h, LPARAM lp) {
        auto* ctx = reinterpret_cast<EnumOwnedPopupCtx*>(lp);
        if (!ctx || !ctx->out) return FALSE;
        if (GetWindowThreadProcessId(h, nullptr) != ctx->tid) return TRUE;
        if (GetWindow(h, GW_OWNER) != ctx->hOwner) return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(h, cls, 64) > 0 && wcscmp(cls, L"Xaml_WindowedPopupClass") == 0) {
            ctx->out->push_back(h);
        }
        return TRUE;
    }

    static void CollectOwnedXamlPopups(HWND hOwner, DWORD tid, std::vector<HWND>& out) {
        out.clear();
        if (!hOwner) return;
        EnumOwnedPopupCtx ctx{hOwner, tid, &out};
        EnumWindows(EnumOwnedXamlPopupsProc, reinterpret_cast<LPARAM>(&ctx));
    }

    static void PromoteNativeTipPopupTopMost(const std::shared_ptr<BarState>& bar, const std::vector<HWND>* beforeList = nullptr) {
        if (!bar || !bar->hTray || !IsWindow(bar->hTray)) return;
        if (bar->nativeTipPopupHwnd &&
            (!IsWindow(bar->nativeTipPopupHwnd) || GetWindow(bar->nativeTipPopupHwnd, GW_OWNER) != bar->hTray)) {
            bar->nativeTipPopupHwnd = nullptr;
        }
        if (!bar->nativeTipPopupHwnd) {
            std::vector<HWND> afterList;
            CollectOwnedXamlPopups(bar->hTray, GetCurrentThreadId(), afterList);
            HWND found = nullptr;
            if (beforeList) {
                for (HWND h : afterList) {
                    if (std::find(beforeList->begin(), beforeList->end(), h) == beforeList->end()) {
                        found = h;
                        break;
                    }
                }
            }
            if (!found && afterList.size() == 1) {
                found = afterList[0];
            }
            if (!found) {
                double bestDist = 1e18;
                for (HWND h : afterList) {
                    if (!IsWindowVisible(h)) continue;
                    RECT rc{};
                    if (!GetWindowRect(h, &rc)) continue;
                    double cx = static_cast<double>(rc.left + rc.right) * 0.5;
                    double by = static_cast<double>(rc.bottom);
                    double dist = std::abs(cx - static_cast<double>(bar->nativeTipExpectedCenterX))
                        + std::abs(by - static_cast<double>(bar->nativeTipExpectedBottomY));
                    if (dist < bestDist) {
                        bestDist = dist;
                        found = h;
                    }
                }
            }
            bar->nativeTipPopupHwnd = found;
        }
        if (bar->nativeTipPopupHwnd && IsWindow(bar->nativeTipPopupHwnd)) {
            SetWindowPos(bar->nativeTipPopupHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }

    class TooltipTask : public ITask {
    public:
        std::shared_ptr<BarState> bar;
        std::shared_ptr<FrameworkElement> frame;
        bool show = false;
        std::wstring text;
        RECT anchorRect{};
        double scale = 1.0;

        TooltipTask(std::shared_ptr<BarState> b, std::shared_ptr<FrameworkElement> f,
            bool s, std::wstring t, RECT rc, double sc)
            : bar(std::move(b)), frame(std::move(f)), show(s), text(std::move(t)), anchorRect(rc), scale(sc) {}

        void Run() override {
            if (!bar) return;
            if (!show || text.empty() || !frame || !*frame) {
                if (!bar->nativeTipPopup || !*(bar->nativeTipPopup)) {
                    bar->nativeTipClosing = false;
                    bar->nativeTipOpen = false;
                    bar->nativeTipOpenAtomic.store(false);
                    return;
                }
                if (!frame || !*frame) {
                    CloseNativeToolTipOnUiThread(bar);
                    return;
                }
                try {
                    if (!bar->nativeTipPopup->IsOpen()) {
                        bar->nativeTipClosing = false;
                        bar->nativeTipOpen = false;
                        bar->nativeTipOpenAtomic.store(false);
                        return;
                    }
                    if (bar->nativeTipClosing) return;

                    bar->nativeTipClosing = true;
                    uint64_t myGen = ++bar->nativeTipAnimGen;

                    winrt::Windows::UI::Composition::Visual vis{ nullptr };
                    winrt::Windows::UI::Composition::Compositor comp{ nullptr };
                    if (bar->nativeTipBorder && *(bar->nativeTipBorder)) {
                        vis = Hosting::ElementCompositionPreview::GetElementVisual(*bar->nativeTipBorder);
                        if (vis) comp = vis.Compositor();
                    }
                    if (vis && comp) {
                        auto batch = comp.CreateScopedBatch(winrt::Windows::UI::Composition::CompositionBatchTypes::Animation);
                        auto anim = comp.CreateScalarKeyFrameAnimation();
                        auto ease = comp.CreateCubicBezierEasingFunction({0.25f, 0.1f}, {0.25f, 1.0f});
                        anim.InsertKeyFrame(0.88f, 0.0f, ease);
                        anim.InsertKeyFrame(1.0f, 0.0f);
                        anim.Duration(std::chrono::milliseconds(182));
                        vis.StartAnimation(L"Opacity", anim);
                        batch.End();
                        std::weak_ptr<BarState> weakBar = bar;
                        batch.Completed([weakBar, myGen](winrt::Windows::Foundation::IInspectable const&, winrt::Windows::UI::Composition::CompositionBatchCompletedEventArgs const&) {
                            if (auto sb = weakBar.lock()) {
                                if (sb->nativeTipAnimGen == myGen) {
                                    if (sb->nativeTipPopup && *(sb->nativeTipPopup)) {
                                        try { sb->nativeTipPopup->IsOpen(false); } catch (...) {}
                                    }
                                    sb->nativeTipClosing = false;
                                    sb->nativeTipOpen = false;
                                    sb->nativeTipOpenAtomic.store(false);
                                }
                            }
                        });
                    } else {
                        bar->nativeTipPopup->IsOpen(false);
                        bar->nativeTipClosing = false;
                        bar->nativeTipOpen = false;
                        bar->nativeTipOpenAtomic.store(false);
                    }
                } catch (...) {
                    try { bar->nativeTipPopup->IsOpen(false); } catch (...) {}
                    bar->nativeTipClosing = false;
                    bar->nativeTipOpen = false;
                    bar->nativeTipOpenAtomic.store(false);
                }
                return;
            }
            try {
                if (!frame->IsLoaded()) {
                    CloseNativeToolTipOnUiThread(bar);
                    return;
                }
                auto xr = frame->XamlRoot();
                if (!xr) return;
                double xrScale = xr.RasterizationScale();
                auto xrSize = xr.Size();
                RECT rcTray{};
                if (!GetWindowRect(bar->hTray, &rcTray)) return;
                double effScale = (xrScale > 0.1) ? xrScale : ((scale > 0.1) ? scale : 1.0);
                ElementTheme curTheme = ResolveNativeTipTheme(*frame);
                if (!bar->nativeTipPopup) {
                    Controls::TextBlock tb;
                    tb.TextWrapping(TextWrapping::Wrap);
                    tb.MaxWidth(420.0);
                    tb.IsHitTestVisible(false);

                    Controls::Border noiseLayer;
                    noiseLayer.HorizontalAlignment(HorizontalAlignment::Stretch);
                    noiseLayer.VerticalAlignment(VerticalAlignment::Stretch);
                    noiseLayer.IsHitTestVisible(false);
                    noiseLayer.Opacity(0.024);

                    auto noiseBmp = CreateAcrylicNoiseBitmap(960, 640);
                    std::shared_ptr<Media::ScaleTransform> noiseScale;
                    if (noiseBmp && *noiseBmp) {
                        Media::ScaleTransform st;
                        st.ScaleX(1.0 / effScale);
                        st.ScaleY(1.0 / effScale);
                        Media::ImageBrush imgBrush;
                        imgBrush.ImageSource(*noiseBmp);
                        imgBrush.Stretch(Media::Stretch::None);
                        imgBrush.AlignmentX(Media::AlignmentX::Left);
                        imgBrush.AlignmentY(Media::AlignmentY::Top);
                        imgBrush.Transform(st);
                        noiseLayer.Background(imgBrush);
                        noiseScale = std::make_shared<Media::ScaleTransform>(st);
                    }

                    Controls::Grid grid;
                    grid.IsHitTestVisible(false);
                    grid.Children().Append(noiseLayer);
                    grid.Children().Append(tb);

                    Controls::Border border;
                    border.Child(grid);
                    border.IsHitTestVisible(false);
                    ApplyNativeTipTheme(*frame, border, noiseLayer, tb, curTheme);

                    Controls::Primitives::Popup popup;
                    popup.XamlRoot(xr);
                    popup.ShouldConstrainToRootBounds(false);
                    popup.IsLightDismissEnabled(false);
                    popup.IsHitTestVisible(false);
                    popup.Child(border);

                    std::weak_ptr<BarState> weakBar = bar;
                    bar->nativeTipOpenedToken = popup.Opened(
                        [weakBar](winrt::Windows::Foundation::IInspectable const&, winrt::Windows::Foundation::IInspectable const&) {
                            if (auto sb = weakBar.lock()) {
                                PromoteNativeTipPopupTopMost(sb, nullptr);
                            }
                        });

                    try {
                        Automation::AutomationProperties::SetAccessibilityView(tb, Automation::Peers::AccessibilityView::Raw);
                        Automation::AutomationProperties::SetAccessibilityView(noiseLayer, Automation::Peers::AccessibilityView::Raw);
                        Automation::AutomationProperties::SetAccessibilityView(grid, Automation::Peers::AccessibilityView::Raw);
                        Automation::AutomationProperties::SetAccessibilityView(border, Automation::Peers::AccessibilityView::Raw);
                        Automation::AutomationProperties::SetAccessibilityView(popup, Automation::Peers::AccessibilityView::Raw);
                    } catch (...) {}

                    bar->nativeTipPopup = std::make_shared<Controls::Primitives::Popup>(popup);
                    bar->nativeTipBorder = std::make_shared<Controls::Border>(border);
                    bar->nativeTipNoiseLayer = std::make_shared<Controls::Border>(noiseLayer);
                    bar->nativeTipNoiseBmp = noiseBmp;
                    bar->nativeTipNoiseScale = noiseScale;
                    bar->nativeTipText = std::make_shared<Controls::TextBlock>(tb);
                    bar->lastNativeTipTheme = curTheme;
                } else {
                    if (bar->nativeTipPopup->XamlRoot() != xr) {
                        bar->nativeTipPopup->XamlRoot(xr);
                    }
                    if (bar->nativeTipNoiseScale && *(bar->nativeTipNoiseScale)) {
                        try {
                            bar->nativeTipNoiseScale->ScaleX(1.0 / effScale);
                            bar->nativeTipNoiseScale->ScaleY(1.0 / effScale);
                        } catch (...) {}
                    }
                    if (curTheme != bar->lastNativeTipTheme) {
                        ApplyNativeTipTheme(*frame, *bar->nativeTipBorder, *bar->nativeTipNoiseLayer, *bar->nativeTipText, curTheme);
                        bar->lastNativeTipTheme = curTheme;
                    }
                }

                ++bar->nativeTipAnimGen;
                bool wasClosing = bar->nativeTipClosing;
                bar->nativeTipClosing = false;

                bool isOpenNow = bar->nativeTipPopup->IsOpen();
                if (text != bar->lastNativeTipText || !isOpenNow) {
                    bar->nativeTipText->Text(winrt::hstring(text));
                    bar->lastNativeTipText = text;
                }

                bar->nativeTipBorder->Measure(winrt::Windows::Foundation::Size{440.0f, 10000.0f});
                auto ds = bar->nativeTipBorder->DesiredSize();
                double tipW = DMax(20.0, static_cast<double>(ds.Width));
                double tipH = DMax(20.0, static_cast<double>(ds.Height));

                double localCenterX = (static_cast<double>(anchorRect.left + anchorRect.right) * 0.5 - static_cast<double>(rcTray.left)) / effScale;
                double horiz = DMin(DMax(localCenterX - tipW * 0.5, 4.0), DMax(4.0, static_cast<double>(xrSize.Width) - tipW - 4.0));

                bool isTopBar = false;
                if (HMONITOR hMon = MonitorFromWindow(bar->hTray, MONITOR_DEFAULTTONEAREST)) {
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    if (GetMonitorInfoW(hMon, &mi)) {
                        int trayMidY = (rcTray.top + rcTray.bottom) / 2;
                        int monMidY = (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2;
                        isTopBar = (trayMidY < monMidY);
                    }
                }
                double vert = isTopBar ? (static_cast<double>(xrSize.Height) + 8.0) : -(tipH + 8.0);

                bar->nativeTipPopup->HorizontalOffset(horiz);
                bar->nativeTipPopup->VerticalOffset(vert);
                bar->nativeTipExpectedCenterX = static_cast<int>(std::llround(static_cast<double>(rcTray.left) + (horiz + tipW * 0.5) * effScale));
                bar->nativeTipExpectedBottomY = static_cast<int>(std::llround(static_cast<double>(rcTray.top) + (vert + tipH) * effScale));
                bar->lastNativeTipAnchor = anchorRect;

                winrt::Windows::UI::Composition::Visual vis{ nullptr };
                winrt::Windows::UI::Composition::Compositor comp{ nullptr };
                try {
                    vis = Hosting::ElementCompositionPreview::GetElementVisual(*bar->nativeTipBorder);
                    if (vis) comp = vis.Compositor();
                } catch (...) {}

                if (!isOpenNow) {
                    if (vis) {
                        try { vis.StopAnimation(L"Opacity"); vis.Opacity(0.0f); } catch (...) {}
                    }
                    std::vector<HWND> beforePopups;
                    bool tookSnapshot = false;
                    if (!bar->nativeTipPopupHwnd || !IsWindow(bar->nativeTipPopupHwnd)) {
                        CollectOwnedXamlPopups(bar->hTray, GetCurrentThreadId(), beforePopups);
                        tookSnapshot = true;
                    }
                    bar->nativeTipOpenAtomic.store(true);
                    bar->nativeTipPopup->IsOpen(true);
                    PromoteNativeTipPopupTopMost(bar, tookSnapshot ? &beforePopups : nullptr);
                    if (vis && comp) {
                        try {
                            auto anim = comp.CreateScalarKeyFrameAnimation();
                            auto ease = comp.CreateCubicBezierEasingFunction({0.25f, 0.1f}, {0.25f, 1.0f});
                            anim.DelayTime(std::chrono::milliseconds(20));
                            anim.DelayBehavior(winrt::Windows::UI::Composition::AnimationDelayBehavior::SetInitialValueBeforeDelay);
                            anim.InsertKeyFrame(0.0f, 0.0f);
                            anim.InsertKeyFrame(1.0f, 1.0f, ease);
                            anim.Duration(std::chrono::milliseconds(190));
                            vis.StartAnimation(L"Opacity", anim);
                        } catch (...) {
                            try { vis.Opacity(1.0f); } catch (...) {}
                        }
                    } else if (vis) {
                        try { vis.Opacity(1.0f); } catch (...) {}
                    }
                } else {
                    PromoteNativeTipPopupTopMost(bar, nullptr);
                    if (wasClosing && vis && comp) {
                        try {
                            auto anim = comp.CreateScalarKeyFrameAnimation();
                            auto ease = comp.CreateCubicBezierEasingFunction({0.25f, 0.1f}, {0.25f, 1.0f});
                            anim.InsertKeyFrame(1.0f, 1.0f, ease);
                            anim.Duration(std::chrono::milliseconds(140));
                            vis.StartAnimation(L"Opacity", anim);
                        } catch (...) {
                            try { vis.Opacity(1.0f); } catch (...) {}
                        }
                    }
                }
                bar->nativeTipOpen = true;
            } catch (...) {
                bar->nativeTipFailed.store(true);
                CloseNativeToolTipOnUiThread(bar);
            }
        }
    };

    // 仅在 UI 线程调用：注销当前 LayoutUpdated 订阅并清空事件保活与双态缓存（不依赖外部传入的 rep 是否非空）
    static void UnhookEventOnUiThread(const std::shared_ptr<BarState>& bar) {
        if (!bar) return;
        CloseNativeToolTipOnUiThread(bar);
        std::shared_ptr<FrameworkElement> localEvRep = bar->evRep; // 先抓住强引用保活，确保注销时对象未析构
        if (bar->eventHookActive.exchange(false)) {
            if (localEvRep && *localEvRep) {
                try { if (bar->layoutUpdatedToken.value != 0) (*localEvRep).LayoutUpdated(bar->layoutUpdatedToken); } catch (...) {}
            }
            bar->layoutUpdatedToken = winrt::event_token{};
        }
        bar->evRep = nullptr;
        bar->useMarginReserve = false;
        bar->lastAppliedMode = -1;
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
                CloseNativeToolTipOnUiThread(bar);
                StopLeftCompositionAnim(bar, oldRep ? *oldRep : FrameworkElement{nullptr});
                if (oldRep && *oldRep) {
                    try { (*oldRep).ClearValue(UIElement::RenderTransformProperty()); } catch (...) {}
                    try { (*oldRep).ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                    try { (*oldRep).ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                }
                UnhookEventOnUiThread(bar);
                bar->lastAppliedLeftShiftDip = -1.0;
                bar->marginReserveEnterTick = 0;
                bar->exitClearSinceTick = 0;
                bar->exitConfirmPending.store(false);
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
                StopLeftCompositionAnim(bar, rep ? *rep : FrameworkElement{nullptr});
                UnhookEventOnUiThread(bar);
                if (rep && *rep) {
                    try { (*rep).ClearValue(UIElement::RenderTransformProperty()); } catch (...) {}
                    try { (*rep).ClearValue(FrameworkElement::MaxWidthProperty()); } catch (...) {}
                    try { (*rep).ClearValue(FrameworkElement::MarginProperty()); } catch (...) {}
                    try { (*rep).ClearValue(FrameworkElement::HorizontalAlignmentProperty()); } catch (...) {}
                }
                if (bar) {
                    bar->lastAppliedLeftShiftDip = -1.0;
                    bar->marginReserveEnterTick = 0;
                    bar->exitClearSinceTick = 0;
                    bar->exitConfirmPending.store(false);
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
        uint64_t lastAckedRootsGen = 0;
        LONG pendingRefreshReq = 0;
        ULONGLONG lastRootRefreshReqTick = 0;
    };

    // 通过 FindWindowExW 跨 Z 序 band 遍历副屏任务栏，避免 Win11 打开副屏开始菜单时 EnumWindows 漏掉被提层的窗口
    static void CollectAllTrays(std::vector<HWND>& out) {
        out.clear();
        HWND hMain = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (hMain && IsWindow(hMain)) out.push_back(hMain);
        DWORD selfPid = GetCurrentProcessId();
        HWND hCur = nullptr;
        for (int i = 0; i < 32; ++i) {
            hCur = FindWindowExW(nullptr, hCur, L"Shell_SecondaryTrayWnd", nullptr);
            if (!hCur) break;
            bool dup = false;
            for (HWND e : out) { if (e == hCur) { dup = true; break; } }
            if (dup) break;
            if (!IsWindowVisible(hCur)) continue;
            DWORD pid = 0;
            GetWindowThreadProcessId(hCur, &pid);
            if (pid != selfPid) continue;
            out.push_back(hCur);
        }
    }

    static double QueryTraySystemLeftPx(HWND hTray) {
        if (!hTray || !IsWindow(hTray)) return 0.0;
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return 0.0;
        double minX = 0.0;
        IUIAutomation* pUia = GetWorkerUia();
        if (!pUia) return 0.0;
        IUIAutomationElement* pTrayEl = nullptr;
        IUIAutomationCondition* pCond = nullptr;
        IUIAutomationElementArray* pArr = nullptr;
        try {
            if (SUCCEEDED(pUia->ElementFromHandle(hTray, &pTrayEl)) && pTrayEl) {
                VARIANT v;
                VariantInit(&v);
                v.vt = VT_I4;
                v.lVal = 50000; // Button
                if (SUCCEEDED(pUia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &pCond)) && pCond) {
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

    static bool IsSystemTaskbarCenterAligned() {
        DWORD val = 1;
        DWORD cb = sizeof(val);
        LSTATUS st = RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
            L"TaskbarAl",
            RRF_RT_REG_DWORD,
            nullptr,
            &val,
            &cb);
        if (st != ERROR_SUCCESS) return true;
        return val != 0;
    }

    static DWORD WorkerOneStep(SharedMemClient* shm, WorkerCtx* ctx) {
        DWORD nextWaitMs = kWorkerIdleWaitMs;
        try {
            HWND hTrayNow = FindWindowW(L"Shell_TrayWnd", nullptr);
            DWORD curTrayPid = 0;
            if (hTrayNow) GetWindowThreadProcessId(hTrayNow, &curTrayPid);
            if (curTrayPid != GetCurrentProcessId()) {
                g_bars.clear();
                return nextWaitMs;
            }
            if (!shm->OpenExisting()) return nextWaitMs;

            TMReserveShared* sh = shm->p;
            if (!sh) return nextWaitMs;
            if (sh->magic != TM_SHARED_MAGIC || sh->version != TM_SHARED_VERSION) return nextWaitMs;

            uint64_t curGen = g_rootsGeneration.load();
            if (curGen != ctx->lastAckedRootsGen) {
                ctx->lastAckedRootsGen = curGen;
                if (ctx->pendingRefreshReq > 0) {
                    InterlockedExchange(&sh->rootRefreshAck, ctx->pendingRefreshReq);
                }
                for (auto& b : g_bars) {
                    if (!b->rep || !b->frame) {
                        b->lastLocateTryTick = 0;
                        b->locateFailCount = 0;
                    }
                }
            }

            std::vector<HWND> trays;
            CollectAllTrays(trays);

            for (size_t i = 0; i < g_bars.size();) {
                auto& b = g_bars[i];
                bool found = false;
                for (HWND h : trays) { if (h == b->hTray) { found = true; break; } }
                if (!found && b->hTray && IsWindow(b->hTray) && IsWindowVisible(b->hTray)) {
                    DWORD pid = 0;
                    GetWindowThreadProcessId(b->hTray, &pid);
                    wchar_t cls[64] = {};
                    if (pid == GetCurrentProcessId() && GetClassNameW(b->hTray, cls, 64) > 0 &&
                        wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
                        trays.push_back(b->hTray);
                        found = true;
                    }
                }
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
                InterlockedExchange(&sh->nativeTooltipReady, 0);
                InterlockedExchange(&sh->dllStatus, (g_restoreOutstanding.load() <= 0) ? 3 : 4);
                return nextWaitMs;
            }

            LONG tipSeq = InterlockedCompareExchange(&sh->tooltipSeq, 0, 0);
            LONG tipVis = InterlockedCompareExchange(&sh->tooltipVisible, 0, 0);
            bool centerAligned = IsSystemTaskbarCenterAligned();
            bool targetTipReady = false;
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

                bool trayGeomChanged = !bar->lastPostedValid
                    || bar->lastPostedScale != scale
                    || bar->lastPostedTrayRect.left != rcTray.left
                    || bar->lastPostedTrayRect.top != rcTray.top
                    || bar->lastPostedTrayRect.right != rcTray.right
                    || bar->lastPostedTrayRect.bottom != rcTray.bottom;
                bool tipOpenNow = bar->nativeTipOpenAtomic.load();
                if ((bar->cachedSysLeftPx <= 0.0 || trayGeomChanged || nowTick - bar->sysLeftTick >= kSysTrayRefreshMs) &&
                    !(tipOpenNow && bar->cachedSysLeftPx > 0.0)) {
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
                    bar->locateFailCount = 0;
                    bar->lastPostedValid = false;
                    bar->hasQueriedBoundsOnce = false;
                    bar->lastBoundsQueryTick = 0;
                    bar->settleDueTick = 0;
                    bar->layoutDirty.store(false);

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
                    if (bar->lastLocateTryTick == 0 || nowTick - bar->lastLocateTryTick > 2000) {
                        bar->lastLocateTryTick = nowTick;
                        if (LocateMainFrameForTray(hTray, bar)) {
                            bar->locateFailCount = 0;
                        } else {
                            bar->locateFailCount++;
                            bool rootsEmpty = false;
                            {
                                std::lock_guard<std::mutex> lk(g_cachedRootsMtx);
                                rootsEmpty = g_cachedRoots.empty();
                            }
                            int thresh = rootsEmpty ? 1 : 2;
                            if (bar->locateFailCount >= thresh &&
                                (ctx->lastRootRefreshReqTick == 0 || nowTick - ctx->lastRootRefreshReqTick >= 10000)) {
                                ctx->lastRootRefreshReqTick = nowTick;
                                ctx->pendingRefreshReq = InterlockedIncrement(&sh->rootRefreshReq);
                            }
                        }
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
                    // 左对齐分支（原生小组件固定槽位模型）：左保护红线 = TM 右缘 + 8 DIP（200% = 16px）
                    mode = 1;
                    targetBoundaryPx = static_cast<double>(tmLeftPx + reqWidth) + kLeftGapDip * scale;
                } else if (isTmBar) {
                    // 右侧默认分支：右保护红线 = TM 左边缘 - 间距
                    mode = 0;
                    targetBoundaryPx = static_cast<double>(tmLeftPx) - kGapDip * scale;
                } else {
                    // 无 TM 屏：保护本屏托盘/时钟
                    mode = 0;
                    targetBoundaryPx = sysLeftPx - kGapDip * scale;
                }

                // 事件驱动 + 输入变化即时触发 + 低频兜底：
                //   LayoutUpdated 仅唤醒 worker；此处先执行 UIA 查询取得最新边界，再决定是否投递 ApplyTask
                bool neverApplied = !bar->applied.load();
                bool inputChanged = !bar->lastPostedValid
                    || bar->lastPostedTargetPx != targetBoundaryPx
                    || bar->lastPostedMode != mode
                    || bar->lastPostedIsTm != isTmBar
                    || bar->lastPostedCenterAligned != centerAligned
                    || bar->lastPostedScale != scale
                    || bar->lastPostedSysLeftPx != sysLeftPx
                    || bar->lastPostedTrayRect.left != rcTray.left
                    || bar->lastPostedTrayRect.top != rcTray.top
                    || bar->lastPostedTrayRect.right != rcTray.right
                    || bar->lastPostedTrayRect.bottom != rcTray.bottom;
                bool steadyDue = (nowTick - bar->lastPostApplyTick >= kSteadyCheckMs);

                bool layoutTriggered = bar->layoutDirty.exchange(false);
                if (layoutTriggered) {
                    bar->settleDueTick = nowTick + kLayoutSettleMs;
                }
                bool settleDue = (bar->settleDueTick != 0 && nowTick >= bar->settleDueTick);
                if (settleDue) {
                    bar->settleDueTick = 0;
                }

                ULONGLONG uiaInterval = bar->eventHookActive.load() ? kIdleUiaFallbackMs : kSteadyCheckMs;
                bool needBoundsQuery = !tipOpenNow && (
                    !bar->hasQueriedBoundsOnce
                    || layoutTriggered
                    || settleDue
                    || inputChanged
                    || neverApplied
                    || (nowTick - bar->lastBoundsQueryTick >= uiaInterval));

                // UIA 查询按钮（含开始/搜索/任务视图）左右边界只在 worker 后台线程执行（UI 线程零 UIA 调用，杜绝 COM 重入与死锁）
                bool boundsChanged = false;
                if (needBoundsQuery) {
                    double qMinL = 0.0, qMaxR = 0.0, qStartL = 0.0;
                    bool qHasStart = false;
                    if (QueryAppButtonsBounds(hTray, scale, qMinL, qMaxR, qHasStart, qStartL)) {
                        boundsChanged = !bar->hasQueriedBoundsOnce
                            || std::abs(qMaxR - bar->lastQueriedMaxRight) > 3.0
                            || std::abs(qMinL - bar->lastQueriedMinLeft) > 3.0
                            || qHasStart != bar->evHasStartBtn.load();
                        bar->evMinAppLeftPx.store(qMinL);
                        bar->evMaxAppRightPx.store(qMaxR);
                        bar->evStartLeftPx.store(qStartL);
                        bar->evHasStartBtn.store(qHasStart);
                        bar->evBoundsValid.store(true);
                        if (isTmBar) {
                            LONG reportedStart = bar->leftAnimActiveAtomic.load()
                                ? bar->leftAnimLockScreenX.load()
                                : (qHasStart ? static_cast<LONG>(std::llround(qStartL)) : 0);
                            InterlockedExchange(&sh->startLeftScreen, reportedStart);
                        }
                        bar->lastQueriedMinLeft = qMinL;
                        bar->lastQueriedMaxRight = qMaxR;
                        bar->hasQueriedBoundsOnce = true;
                    }
                    bar->lastBoundsQueryTick = nowTick;
                }

                if (neverApplied || inputChanged || steadyDue || boundsChanged || layoutTriggered || settleDue) {
                    if (!bar->applyInFlight.load()) {
                        auto task = std::make_shared<ApplyTask>(bar, bar->frame, bar->rep,
                            targetBoundaryPx, sysLeftPx, scale, mode, centerAligned);
                        bar->applyInFlight.store(true);
                        if (PostTaskAsync(bar->hMsgWnd, task)) {
                            bar->lastPostedValid = true;
                            bar->lastPostedTargetPx = targetBoundaryPx;
                            bar->lastPostedMode = mode;
                            bar->lastPostedIsTm = isTmBar;
                            bar->lastPostedCenterAligned = centerAligned;
                            bar->lastPostedScale = scale;
                            bar->lastPostedSysLeftPx = sysLeftPx;
                            bar->lastPostedTrayRect = rcTray;
                            bar->lastPostApplyTick = nowTick;
                            if (isTmBar) {
                                InterlockedExchange(&sh->slotLeftScreen, static_cast<LONG>(std::llround(targetBoundaryPx)));
                                InterlockedExchange(&sh->slotTrayLeft, static_cast<LONG>(std::llround(sysLeftPx)));
                            }
                        } else {
                            bar->applyInFlight.store(false);
                            bar->hMsgWnd = nullptr;
                            bar->hMsgWndAtomic.store(0);
                            bar->lastMsgWndTryTick = 0;
                        }
                    } else if (layoutTriggered || boundsChanged) {
                        ULONGLONG soon = nowTick + 60;
                        if (bar->settleDueTick == 0 || soon < bar->settleDueTick) {
                            bar->settleDueTick = soon;
                        }
                    }
                }

                bool exitPending = bar->exitConfirmPending.load();
                if (exitPending) {
                    ULONGLONG soon = nowTick + 100;
                    if (bar->settleDueTick == 0 || soon < bar->settleDueTick) {
                        bar->settleDueTick = soon;
                    }
                }
                if (bar->settleDueTick != 0) {
                    ULONGLONG rem = (bar->settleDueTick > nowTick) ? (bar->settleDueTick - nowTick) : 20;
                    DWORD waitCand = static_cast<DWORD>(rem < 20 ? 20 : rem);
                    if (waitCand < nextWaitMs) nextWaitMs = waitCand;
                }

                if (bar->applied.load()) anyApplied = true;

                if (isTmBar) {
                    bool readyHere = bar->applied.load() && !bar->nativeTipFailed.load() &&
                        bar->frame && bar->hMsgWnd && IsWindow(bar->hMsgWnd);
                    if (readyHere) targetTipReady = true;
                    if (readyHere && (tipSeq != bar->lastPostedTooltipSeq || (tipVis != 0) != bar->lastPostedTooltipVis)) {
                        RECT anc{};
                        std::wstring tipText;
                        if (tipVis != 0) {
                            LONG aL = InterlockedCompareExchange(&sh->tooltipAnchorLeft, 0, 0);
                            LONG aT = InterlockedCompareExchange(&sh->tooltipAnchorTop, 0, 0);
                            LONG aW = InterlockedCompareExchange(&sh->tooltipAnchorWidth, 0, 0);
                            LONG aH = InterlockedCompareExchange(&sh->tooltipAnchorHeight, 0, 0);
                            anc = RECT{ aL, aT, aL + aW, aT + aH };
                            wchar_t buf[2048] = {};
                            for (size_t k = 0; k < 2047; ++k) {
                                wchar_t ch = sh->tooltipText[k];
                                buf[k] = ch;
                                if (ch == L'\0') break;
                            }
                            buf[2047] = L'\0';
                            tipText = buf;
                        }
                        auto ttTask = std::make_shared<TooltipTask>(bar, bar->frame, tipVis != 0, std::move(tipText), anc, scale);
                        if (PostTaskAsync(bar->hMsgWnd, ttTask)) {
                            bar->lastPostedTooltipSeq = tipSeq;
                            bar->lastPostedTooltipVis = (tipVis != 0);
                        }
                    }
                } else if (bar->lastPostedTooltipVis && bar->hMsgWnd && IsWindow(bar->hMsgWnd)) {
                    auto ttHide = std::make_shared<TooltipTask>(bar, bar->frame, false, L"", RECT{}, scale);
                    if (PostTaskAsync(bar->hMsgWnd, ttHide)) {
                        bar->lastPostedTooltipVis = false;
                    }
                }
            }

            InterlockedExchange(&sh->nativeTooltipReady, targetTipReady ? 1 : 0);
            InterlockedExchange(&sh->dllStatus, anyApplied ? 2 : 4);
        } catch (...) {}
        return nextWaitMs;
    }

    static DWORD WINAPI ReserveWorkerThread(LPVOID) {
        HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        (void)hrCo;
        HANDLE hWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_hWakeWorker.store(hWake);
        auto shm = std::make_unique<SharedMemClient>();
        auto ctx = std::make_unique<WorkerCtx>();
        DWORD nextWaitMs = kWorkerIdleWaitMs;
        for (;;) {
            if (hWake && shm->hExtWake) {
                HANDLE waitHandles[2] = { hWake, shm->hExtWake };
                WaitForMultipleObjects(2, waitHandles, FALSE, nextWaitMs);
            } else if (hWake) {
                WaitForSingleObject(hWake, nextWaitMs);
            } else {
                Sleep(nextWaitMs);
            }
            try {
                nextWaitMs = WorkerOneStep(shm.get(), ctx.get());
            } catch (...) {
                nextWaitMs = kWorkerIdleWaitMs;
            }
        }
        if (hWake) {
            g_hWakeWorker.store(nullptr);
            CloseHandle(hWake);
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

            {
                std::lock_guard<std::mutex> lk(g_diagMtx);
                g_diag = diag;
            }
            // Resolve handle->IInspectable in SetSite's native COM call context (the only context where it works reliably).
            // Always allow refresh on subsequent IXDE activations (hotplug / XAML root rebuild).
            ResolveAndCacheVisualRoots(diag);

            static std::atomic<bool> started{false};
            bool expected = false;
            if (started.compare_exchange_strong(expected, true)) {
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
