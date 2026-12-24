// TMTaskbarReserve.cpp
// 随 TrafficMonitor 同目录分发的 Win11 任务栏原生区域预留模块。
// 通过 Windows 公开诊断接口 InitializeXamlDiagnosticsEx 以 TAP 方式进入任务栏 XAML 视觉树，
// 给主任务栏 Taskbar.TaskbarFrame 设置右边距，让任务栏按钮排布原生让出紧贴系统托盘左侧的一块固定区域。
// 通信方式：与主程序共享的命名内存块 Local\TMReserveShared_v1_S<SessionId>（纯对齐 LONG 原子读写，无锁无死锁）。
// 安全保证：
//   1) 所有 XAML 属性读写均通过 WH_CALLWNDPROC + SendMessageTimeout 投递到任务栏 UI 线程瞬间完成，绝不阻塞 UI 线程；
//   2) 主程序主动关闭/退出会立即还原 Margin；若主程序被强杀或卡死（进程句柄信号触发或心跳超时 6 秒），自动还原 Margin；
//   3) explorer 重启后旧进程内的 worker 检测到自身不再是当前任务栏进程，自动停止写入与修改，绝不干扰新进程；
//   4) 不修改任何系统注册表项（不改任务栏合并设置），不修改按钮合并策略，不精简也不隐藏 TrafficMonitor 窗口。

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
#include <atomic>
#include <cmath>

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;

namespace {
    const CLSID CLSID_TMReserveTap =
        {0xb4e29a10, 0x6f3c, 0x4a5d, {0x9e, 0x12, 0x3c, 0x7a, 0x8b, 0x9d, 0x0e, 0x5f}};

    const LONG TM_SHARED_MAGIC = 0x54524D53;
    const LONG TM_SHARED_VERSION = 1;

#pragma pack(push, 4)
    struct TMReserveShared {
        volatile LONG magic;
        volatile LONG version;
        volatile LONG explorerPid;       // DLL 写入：当前驻留 explorer PID
        volatile LONG dllHeartbeat;      // DLL 写入：心跳
        volatile LONG dllStatus;         // DLL 写入：0=初始化 1=XAML已连接待命 2=预留生效中 3=已还原/停用 4=正在定位/重试
        volatile LONG slotLeftScreen;    // DLL 写入：主程序窗口应放置的屏幕 X 左坐标
        volatile LONG slotTrayLeft;      // DLL 写入：托盘左边缘屏幕像素
        volatile LONG reserved0;
        volatile LONG reserved1;

        volatile LONG tmPid;             // 主程序写入：主进程 PID
        volatile LONG enabled;           // 主程序写入：1=请求开启预留 0=请求关闭
        volatile LONG reserveWidthPx;    // 主程序写入：TM 窗口实际宽度（像素）
        volatile LONG tmHeartbeat;       // 主程序写入：主程序心跳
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
            std::wstring name = L"Local\\TMReserveShared_v1_S" + std::to_wstring(sid);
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
        return RegisterWindowMessageW(L"TMTaskbarReserve_Dispatch_Msg_V1");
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
        // 超时兜底：绝不释放后台线程仍在访问的 ap，安全放弃句柄回收
        if (ap->done) CloseHandle(ap->done);
        ap->done = nullptr;
        ap->diag = nullptr;
    }

    // ---------------- XAML 状态（只在 UI 线程回调内读写） ----------------
    static com_ptr<IXamlDiagnostics> g_diag = nullptr;          // 全局常驻引用（TapObject 在 SetSite 时写入）
    static std::shared_ptr<FrameworkElement> g_frame = nullptr;
    static bool g_applied = false;
    static Thickness g_savedMargin{};
    static bool g_hasSavedMargin = false;

    // 供后台 worker 判断的原子镜像（避免跨线程访问 shared_ptr）
    static std::atomic<bool> g_hasFrameAtomic{false};
    static std::atomic<bool> g_appliedAtomic{false};
    static std::atomic<double> g_lastTrayDipAtomic{0.0};

    // ---------------- UI 线程回调：定位主任务栏 TaskbarFrame ----------------
    struct LocateParam {
        com_ptr<IXamlDiagnostics> diag;
        std::shared_ptr<TreeSnapshot> snap;
        double scale = 1.0;
        double trayWinWidthPx = 0.0;
        bool found = false;
    };

    static bool MatchFrameAndReadTray(const FrameworkElement& frame, LocateParam* lp, double* outTrayDip) {
        try {
            if (!frame) return false;
            double fw = frame.ActualWidth();
            double fh = frame.ActualHeight();
            if (fw <= 0 || fh < 30) return false;

            auto parentObj = frame.Parent();
            auto parentFe = parentObj ? parentObj.try_as<FrameworkElement>() : FrameworkElement{nullptr};
            if (!parentFe) return false;
            double pw = parentFe.ActualWidth();
            if (pw <= 0) return false;

            // 主任务栏判定：父容器物理像素宽度 == Shell_TrayWnd 物理像素宽度（排除副容器/小 XAML 岛）
            double pwPx = pw * lp->scale;
            if (std::abs(pwPx - lp->trayWinWidthPx) > 16.0) return false;

            double trayW = 0.0;
            int nc = Media::VisualTreeHelper::GetChildrenCount(parentFe);
            for (int i = 0; i < nc; ++i) {
                auto ch = Media::VisualTreeHelper::GetChild(parentFe, i).try_as<FrameworkElement>();
                if (ch && SafeClassName(ch) == L"SystemTray.SystemTrayFrame") {
                    double tw = ch.ActualWidth();
                    if (tw > 0) { trayW = tw; break; }
                }
            }
            if (trayW <= 0) trayW = pw - fw;
            if (trayW <= 0 || trayW > pw * 0.65) return false;

            *outTrayDip = trayW;
            return true;
        } catch (...) {
            return false;
        }
    }

    static void __stdcall LocateFrameProc(void* p) {
        auto* lp = static_cast<LocateParam*>(p);
        lp->found = false;
        try {
            std::vector<InstanceHandle> tf, tbf;
            {
                std::lock_guard<std::mutex> lk(lp->snap->lock);
                tf = lp->snap->trayFrames;
                tbf = lp->snap->taskbarFrames;
            }

            for (InstanceHandle h : tf) {
                if (lp->found) break;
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
                        if (ch && SafeClassName(ch) == L"Taskbar.TaskbarFrame") {
                            double trayW = 0.0;
                            if (MatchFrameAndReadTray(ch, lp, &trayW)) {
                                if (trayFe.ActualWidth() > 0) trayW = trayFe.ActualWidth();
                                g_frame = std::make_shared<FrameworkElement>(ch);
                                g_hasSavedMargin = false;
                                g_applied = false;
                                lp->found = true;
                                g_hasFrameAtomic.store(true);
                                g_appliedAtomic.store(false);
                                g_lastTrayDipAtomic.store(trayW);
                                return;
                            }
                        }
                    }
                } catch (...) {}
            }

            for (InstanceHandle h : tbf) {
                if (lp->found) break;
                try {
                    ::IInspectable* raw = nullptr;
                    if (FAILED(lp->diag->GetIInspectableFromHandle(h, &raw)) || !raw) continue;
                    winrt::com_ptr<::IInspectable> ins; ins.attach(raw);
                    void* abi = nullptr;
                    if (FAILED(ins.get()->QueryInterface(winrt::guid_of<FrameworkElement>(), &abi)) || !abi) continue;
                    FrameworkElement ch{abi, take_ownership_from_abi};
                    double trayW = 0.0;
                    if (MatchFrameAndReadTray(ch, lp, &trayW)) {
                        g_frame = std::make_shared<FrameworkElement>(ch);
                        g_hasSavedMargin = false;
                        g_applied = false;
                        lp->found = true;
                        g_hasFrameAtomic.store(true);
                        g_appliedAtomic.store(false);
                        g_lastTrayDipAtomic.store(trayW);
                        return;
                    }
                } catch (...) {}
            }
        } catch (...) {
            lp->found = false;
        }
    }

    // ---------------- UI 线程回调：设置或还原 Margin ----------------
    struct MarginParam {
        double scale = 2.0;
        double reqWidthPx = 423.0;
        double trayRightScreenPx = 3840.0; // Shell_TrayWnd 右边缘屏幕像素（多屏/负坐标兼容）
        bool ok = false;
        bool frameDead = false;
        double trayDipUsed = 0.0;
        double trayLeftScreenPx = 0.0;
        long slotLeftScreen = 0;
    };

    static void __stdcall MarginApplyProc(void* p) {
        auto* mp = static_cast<MarginParam*>(p);
        mp->ok = false;
        mp->frameDead = false;
        if (!g_frame || !*g_frame) {
            mp->frameDead = true;
            g_hasFrameAtomic.store(false);
            return;
        }
        try {
            double trayDip = g_lastTrayDipAtomic.load();
            auto parentObj = (*g_frame).Parent();
            auto parentFe = parentObj ? parentObj.try_as<FrameworkElement>() : FrameworkElement{nullptr};
            if (parentFe) {
                int nc = Media::VisualTreeHelper::GetChildrenCount(parentFe);
                for (int i = 0; i < nc; ++i) {
                    auto ch = Media::VisualTreeHelper::GetChild(parentFe, i).try_as<FrameworkElement>();
                    if (ch && SafeClassName(ch) == L"SystemTray.SystemTrayFrame") {
                        double tw = ch.ActualWidth();
                        if (tw > 0) trayDip = tw;
                        break;
                    }
                }
            }
            if (trayDip <= 0) trayDip = 443.5;
            mp->trayDipUsed = trayDip;

            // 公式：TaskbarFrame 右边缘物理 X = 托盘左边缘屏幕像素 - (窗口宽 + 8px缓冲)
            double rightMarginDip = trayDip + (mp->reqWidthPx + 8.0) / mp->scale;
            if (!g_hasSavedMargin) {
                g_savedMargin = (*g_frame).Margin();
                g_hasSavedMargin = true;
            }
            Thickness cur = (*g_frame).Margin();
            if (std::abs(cur.Right - static_cast<float>(rightMarginDip)) > 0.25f) {
                Thickness target{cur.Left, cur.Top, static_cast<float>(rightMarginDip), cur.Bottom};
                (*g_frame).Margin(target);
            }
            g_applied = true;
            g_appliedAtomic.store(true);
            g_lastTrayDipAtomic.store(trayDip);

            mp->trayLeftScreenPx = mp->trayRightScreenPx - trayDip * mp->scale;
            // 主程序窗口位置：距离按钮区右边缘 4px，距离托盘左边缘 4px
            mp->slotLeftScreen = static_cast<long>(std::llround(mp->trayLeftScreenPx - mp->reqWidthPx - 4.0));
            mp->ok = true;
        } catch (...) {
            mp->frameDead = true;
            g_hasFrameAtomic.store(false);
        }
    }

    static void __stdcall MarginRestoreProc(void* p) {
        auto* mp = static_cast<MarginParam*>(p);
        mp->ok = false;
        mp->frameDead = false;
        if (!g_applied) {
            mp->ok = true;
            g_appliedAtomic.store(false);
            return;
        }
        try {
            if (g_frame && *g_frame) {
                if (g_hasSavedMargin) {
                    (*g_frame).Margin(g_savedMargin);
                } else {
                    Thickness cur = (*g_frame).Margin();
                    Thickness target{cur.Left, cur.Top, 0.0f, cur.Bottom};
                    (*g_frame).Margin(target);
                }
            }
            g_applied = false;
            g_appliedAtomic.store(false);
            mp->ok = true;
        } catch (...) {
            g_applied = false;
            g_appliedAtomic.store(false);
            g_frame = nullptr;
            g_hasFrameAtomic.store(false);
            g_hasSavedMargin = false;
            mp->ok = true;
        }
    }

    static bool LocateMainFrame() {
        HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (!hTray || !g_diag) return false;
        RECT rcTray{};
        if (!GetWindowRect(hTray, &rcTray)) return false;
        double scale = GetDpiForWindow(hTray) / 96.0;
        if (scale <= 0.1) scale = 2.0;

        auto snap = std::make_shared<TreeSnapshot>();
        auto watcher = winrt::make_self<Watcher>(snap);
        RunAdviseCall(g_diag, watcher.get(), true);
        RunAdviseCall(g_diag, watcher.get(), false);

        LocateParam lp;
        lp.diag = g_diag;
        lp.snap = snap;
        lp.scale = scale;
        lp.trayWinWidthPx = static_cast<double>(rcTray.right - rcTray.left);
        RunOnUiThread(hTray, LocateFrameProc, &lp, 6000);
        return lp.found;
    }

    struct WorkerCtx {
        HANDLE hTmProc = nullptr;
        DWORD cachedTmPid = 0;
        LONG lastTmHb = -1;
        ULONGLONG lastTmHbTick = 0;
        ULONGLONG lastLocateFailTick = 0;
    };

    // 本函数内局部变量全部为 POD，允许安全使用 SEH __try/__except 拦截任何意外访问异常
    static void WorkerOneStep(SharedMemClient* shm, WorkerCtx* ctx) {
        __try {
            HWND hTrayNow = FindWindowW(L"Shell_TrayWnd", nullptr);
            DWORD curTrayPid = 0;
            if (hTrayNow) GetWindowThreadProcessId(hTrayNow, &curTrayPid);
            bool isCurrentExplorer = (curTrayPid == GetCurrentProcessId());
            if (!isCurrentExplorer || !shm->OpenExisting()) return;

            TMReserveShared* sh = shm->p;
            if (!sh) return;
            if (sh->magic != TM_SHARED_MAGIC || sh->version != TM_SHARED_VERSION) {
                if (g_appliedAtomic.load()) {
                    MarginParam mp;
                    RunOnUiThread(hTrayNow, MarginRestoreProc, &mp, 4000);
                }
                return;
            }

            InterlockedExchange(&sh->explorerPid, static_cast<LONG>(GetCurrentProcessId()));
            InterlockedIncrement(&sh->dllHeartbeat);

            LONG tmPid = InterlockedCompareExchange(&sh->tmPid, 0, 0);
            LONG tmHb = InterlockedCompareExchange(&sh->tmHeartbeat, 0, 0);
            if (tmHb != ctx->lastTmHb) { ctx->lastTmHb = tmHb; ctx->lastTmHbTick = GetTickCount64(); }
            bool hbFresh = (ctx->lastTmHbTick != 0) && ((GetTickCount64() - ctx->lastTmHbTick) < 6000);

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
            bool wantEnable = (enabled == 1 && tmAlive && reqWidth >= 40 && reqWidth < 4000);

            if (wantEnable) {
                if (!g_hasFrameAtomic.load()) {
                    if (GetTickCount64() - ctx->lastLocateFailTick > 2500) {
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

                RECT rcTray{};
                GetWindowRect(hTrayNow, &rcTray);
                double scale = GetDpiForWindow(hTrayNow) / 96.0;
                if (scale <= 0.1) scale = 2.0;

                MarginParam mp;
                mp.scale = scale;
                mp.reqWidthPx = static_cast<double>(reqWidth);
                mp.trayRightScreenPx = static_cast<double>(rcTray.right);
                bool ran = RunOnUiThread(hTrayNow, MarginApplyProc, &mp, 5000);
                if (ran && mp.ok) {
                    InterlockedExchange(&sh->slotLeftScreen, mp.slotLeftScreen);
                    InterlockedExchange(&sh->slotTrayLeft, static_cast<LONG>(std::llround(mp.trayLeftScreenPx)));
                    InterlockedExchange(&sh->dllStatus, 2);
                } else {
                    InterlockedExchange(&sh->dllStatus, 4);
                    if (mp.frameDead) ctx->lastLocateFailTick = 0;
                }
            } else {
                if (g_appliedAtomic.load()) {
                    MarginParam mp;
                    RunOnUiThread(hTrayNow, MarginRestoreProc, &mp, 4000);
                }
                InterlockedExchange(&sh->dllStatus, 3);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static DWORD WINAPI ReserveWorkerThread(LPVOID) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SharedMemClient* shm = new SharedMemClient(); // 堆上常驻，worker 生命周期内不析构
        WorkerCtx* ctx = new WorkerCtx();
        ctx->lastTmHbTick = GetTickCount64();

        for (;;) {
            Sleep(250);
            try {
                WorkerOneStep(shm, ctx);
            } catch (...) {
                // 捕获 C++ 异常，绝不让后台异常逃逸导致 explorer 终止
            }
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

        // 内存注册 COM 类工厂，不依赖注册表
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
