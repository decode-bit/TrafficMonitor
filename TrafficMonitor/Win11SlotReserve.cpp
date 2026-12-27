#include "stdafx.h"
#include "Win11SlotReserve.h"
#include <objbase.h>
#include <sddl.h>
#include <securitybaseapi.h>
#include <atomic>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

namespace {
#pragma pack(push, 4)
    struct TMReserveSharedLocal {
        volatile LONG magic;
        volatile LONG version;
        volatile LONG explorerPid;
        volatile LONG dllHeartbeat;
        volatile LONG dllStatus;
        volatile LONG slotLeftScreen;
        volatile LONG slotTrayLeft;
        volatile LONG tmLeftPx;
        volatile LONG tmTopPx;

        volatile LONG tmPid;
        volatile LONG enabled;
        volatile LONG reserveWidthPx;
        volatile LONG tmHeartbeat;
        volatile LONG taskbarHwndLo;   //目标任务栏窗口句柄低 32 位（主屏 Shell_TrayWnd 或副屏 Shell_SecondaryTrayWnd）
        volatile LONG taskbarHwndHi;   //目标任务栏窗口句柄高 32 位
        volatile LONG slotSide;        //TM 停靠侧向：0 = 任务栏右侧（默认），1 = 任务栏左侧（左对齐分支）
        volatile LONG rootRefreshReq;  //DLL 写入：请求主程序重新触发 IXDE 刷新视觉树根缓存
        volatile LONG rootRefreshAck;  //DLL 写入：已完成刷新并确认的请求序号
        volatile LONG startLeftScreen;     //DLL 写入：目标任务栏「开始」按钮当前真实屏幕左边缘 X（像素）
        volatile LONG nativeTooltipReady;  //DLL 写入：1 = 原生 XAML ToolTip 就绪
        volatile LONG tooltipVisible;      //主程序写入：1 = 显示，0 = 隐藏
        volatile LONG tooltipSeq;          //主程序写入：每次更新递增
        volatile LONG tooltipAnchorLeft;   //主程序写入：TM 屏幕左边缘（像素）
        volatile LONG tooltipAnchorTop;    //主程序写入：TM 屏幕上边缘（像素）
        volatile LONG tooltipAnchorWidth;  //主程序写入：TM 宽度（像素）
        volatile LONG tooltipAnchorHeight; //主程序写入：TM 高度（像素）
        wchar_t tooltipText[2048];         //主程序写入：UTF-16 提示正文（'\0' 结尾）
    };
#pragma pack(pop)

    const LONG TM_SHARED_MAGIC_LOCAL = 0x54524D53;
    const LONG TM_SHARED_VERSION_LOCAL = 8;

    // 与 TMTaskbarReserve.dll 中 DllGetClassObject 导出的 TAP COM 类 CLSID 严格一致
    const CLSID CLSID_TMReserveTapLocal =
        {0xb4e29a10, 0x6f3c, 0x4a5d, {0x9e, 0x12, 0x3c, 0x7a, 0x8b, 0x9d, 0x0e, 0x5f}};

    using PFN_IXDE = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

    std::atomic<long> g_injectingFlag{0};

    // 独立 SEH 包装函数：内部不含需要析构的 C++ 对象，避免 C2712
    HRESULT CallIxdeSafe(PFN_IXDE fn, LPCWSTR connName, DWORD targetPid, LPCWSTR dllPath)
    {
        HRESULT hr = E_FAIL;
        __try
        {
            hr = fn(connName, targetPid, L"", dllPath, CLSID_TMReserveTapLocal, nullptr);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            hr = static_cast<HRESULT>(0xE0000002);
        }
        return hr;
    }
}

CWin11SlotReserve::~CWin11SlotReserve()
{
    Detach();
    if (m_pView)
    {
        ::UnmapViewOfFile(m_pView);
        m_pView = nullptr;
    }
    if (m_hMap)
    {
        ::CloseHandle(m_hMap);
        m_hMap = nullptr;
    }
    if (m_hWakeEvent)
    {
        ::CloseHandle(m_hWakeEvent);
        m_hWakeEvent = nullptr;
    }
}

bool CWin11SlotReserve::EnsureSharedMem()
{
    if (m_pView && m_hMap && m_hWakeEvent)
        return true;

    DWORD sid = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
    std::wstring name = L"Local\\TMReserveShared_v8_S" + std::to_wstring(sid);
    std::wstring wakeName = L"Local\\TMReserveWake_v8_S" + std::to_wstring(sid);

    // Medium IL 兼容安全描述符（修复 Standard 版在 UAC 管理员权限下运行时的权限问题）：
    //   DACL：允许 SYSTEM、Administrators 与已认证用户（AU，Authenticated Users）完全访问（替代 Everyone/WD 收紧最小权限；普通与 UAC 提权会话下的用户及 explorer 均属 AU，均可正常访问）；
    //   Mandatory Label：显式设为 Medium（S-1-16-8192），使 High IL 创建的内核对象不被 MIC 阻止 Medium IL 进程写入。
    PSECURITY_DESCRIPTOR pSd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    LPSECURITY_ATTRIBUTES pSa = nullptr;
    if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)S:(ML;;;;;S-1-16-8192)",
            SDDL_REVISION_1, &pSd, nullptr) && pSd)
    {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = pSd;
        sa.bInheritHandle = FALSE;
        pSa = &sa;
    }

    if (!m_hWakeEvent)
    {
        m_hWakeEvent = ::CreateEventW(pSa, FALSE, FALSE, wakeName.c_str());
    }

    if (m_pView && m_hMap)
    {
        if (pSd)
            ::LocalFree(pSd);
        return true;
    }

    HANDLE hMap = ::CreateFileMappingW(INVALID_HANDLE_VALUE, pSa, PAGE_READWRITE, 0, sizeof(TMReserveSharedLocal), name.c_str());
    DWORD createErr = ::GetLastError();
    if (pSd)
        ::LocalFree(pSd);
    if (!hMap)
        return false;

    auto* p = reinterpret_cast<TMReserveSharedLocal*>(::MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(TMReserveSharedLocal)));
    if (!p)
    {
        ::CloseHandle(hMap);
        return false;
    }

    if (createErr != ERROR_ALREADY_EXISTS || p->magic != TM_SHARED_MAGIC_LOCAL || p->version != TM_SHARED_VERSION_LOCAL)
    {
        ::ZeroMemory(p, sizeof(TMReserveSharedLocal));
        InterlockedExchange(&p->version, TM_SHARED_VERSION_LOCAL);
        InterlockedExchange(&p->magic, TM_SHARED_MAGIC_LOCAL);
    }

    m_hMap = hMap;
    m_pView = p;
    return true;
}

bool CWin11SlotReserve::CheckDllAliveAndMaybeInject(DWORD trayPid)
{
    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    if (!sh || !trayPid)
        return false;

    LONG hb = InterlockedCompareExchange(&sh->dllHeartbeat, 0, 0);
    if (hb != m_lastDllHb)
    {
        m_lastDllHb = hb;
        m_lastDllHbTick = ::GetTickCount64();
    }

    LONG expPid = InterlockedCompareExchange(&sh->explorerPid, 0, 0);
    bool alive = (expPid == static_cast<LONG>(trayPid)) && (m_lastDllHbTick != 0) && (::GetTickCount64() - m_lastDllHbTick < 2500);
    LONG req = InterlockedCompareExchange(&sh->rootRefreshReq, 0, 0);
    LONG ack = InterlockedCompareExchange(&sh->rootRefreshAck, 0, 0);
    bool needRootRefresh = alive && (req > 0) && (req != ack) && (req != m_lastHandledRefreshReq);
    if (alive && !needRootRefresh)
        return true;

    wchar_t exePath[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dllPath = exePath;
    size_t pos = dllPath.find_last_of(L"\\/");
    if (pos != std::wstring::npos)
        dllPath = dllPath.substr(0, pos + 1);
    dllPath += L"TMTaskbarReserve.dll";

    if (::GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;

    // 目标 PID 统一锚定主屏 Shell_TrayWnd 所属 explorer 进程（多显示器下主副屏任务栏同属该进程）
    DWORD targetPid = trayPid;
    HWND hMainTray = ::FindWindowW(L"Shell_TrayWnd", nullptr);
    if (hMainTray)
    {
        DWORD pidMain = 0;
        ::GetWindowThreadProcessId(hMainTray, &pidMain);
        if (pidMain)
            targetPid = pidMain;
    }

    ULONGLONG now = ::GetTickCount64();
    ULONGLONG cooldownMs = needRootRefresh ? 5000 : 8000;
    if (now - m_lastInjectTick >= cooldownMs)
    {
        long expected = 0;
        if (!g_injectingFlag.compare_exchange_strong(expected, 1))
            return false;
        m_lastInjectTick = now;
        if (needRootRefresh)
            m_lastHandledRefreshReq = req;

        struct Param { std::wstring path; DWORD pid; };
        auto* p = new Param{ dllPath, targetPid };
        HANDLE hJob = ::CreateThread(nullptr, 0, [](LPVOID raw) -> DWORD {
            auto* pp = reinterpret_cast<Param*>(raw);
            std::wstring path = pp->path;
            DWORD pid = pp->pid;
            delete pp;

            HRESULT hrCo = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            bool coOk = (hrCo == S_OK || hrCo == S_FALSE);

            // 仅加载系统 Windows.UI.Xaml.dll 以取得导出的 InitializeXamlDiagnosticsEx 函数指针，进程内缓存不释放
            static HMODULE s_wux = ::LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            static PFN_IXDE s_ixde = s_wux
                ? reinterpret_cast<PFN_IXDE>(::GetProcAddress(s_wux, "InitializeXamlDiagnosticsEx"))
                : nullptr;

            if (s_ixde)
            {
                wchar_t fullPath[MAX_PATH] = {};
                DWORD len = ::GetFullPathNameW(path.c_str(), MAX_PATH, fullPath, nullptr);
                LPCWSTR dllFull = (len > 0 && len < MAX_PATH) ? fullPath : path.c_str();

                // Windows.UI.Xaml.dll 内置默认诊断通道名为 VisualDiagConnection（1 号连接 VisualDiagConnection1），
                // InitializeXamlDiagnosticsEx 按连接名在 IConnectionManager 中查表，必须使用内置名才能命中目标进程诊断服务。
                std::wstring connName = L"VisualDiagConnection1";

                // 外部进程直接调用 InitializeXamlDiagnosticsEx，系统负责在目标 explorer PID 中加载 TAP DLL
                // 并通过 COM 创建 CLSID_TMReserveTap 实例（DllGetClassObject -> IObjectWithSite::SetSite）。
                (void)CallIxdeSafe(s_ixde, connName.c_str(), pid, dllFull);
            }

            if (coOk)
                ::CoUninitialize();
            g_injectingFlag.store(0);
            return 0;
        }, p, 0, nullptr);
        if (hJob)
            ::CloseHandle(hJob);
        else
        {
            delete p;
            g_injectingFlag.store(0);
        }
    }
    return false;
}

void CWin11SlotReserve::Sync(bool enable, HWND hwndTmWnd, HWND hTaskbarShell, bool tmOnLeft, bool useOverrideLeft, int overrideLeftPx)
{
    if (!enable || !hwndTmWnd || !::IsWindow(hwndTmWnd) || !hTaskbarShell)
    {
        if (m_wasEnabled)
            Release();
        return;
    }

    RECT rcWnd{};
    if (!::GetWindowRect(hwndTmWnd, &rcWnd))
        return;
    int w = rcWnd.right - rcWnd.left;
    int h = rcWnd.bottom - rcWnd.top;
    if (w < 40 || w > 3000)
        return;

    RECT rcTray{};
    bool trayOk = (::GetWindowRect(hTaskbarShell, &rcTray) != FALSE);
    bool tmInsideTray = trayOk &&
        rcWnd.top >= rcTray.top - 20 && rcWnd.bottom <= rcTray.bottom + 20 &&
        rcWnd.left >= rcTray.left && rcWnd.right <= rcTray.right + 20;

    if (!EnsureSharedMem())
        return;

    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    DWORD trayPid = 0;
    ::GetWindowThreadProcessId(hTaskbarShell, &trayPid);

    InterlockedExchange(&sh->tmPid, static_cast<LONG>(::GetCurrentProcessId()));
    ULONGLONG now = ::GetTickCount64();
    if (now - m_lastHbWriteTick >= 250 || m_lastHbWriteTick == 0)
    {
        m_lastHbWriteTick = now;
        InterlockedIncrement(&sh->tmHeartbeat);
    }

    if (tmInsideTray)
    {
        int slotLeftToReport = rcWnd.left;
        if (useOverrideLeft)
        {
            int maxLeft = (rcTray.right - w > rcTray.left) ? (rcTray.right - w) : rcTray.left;
            if (overrideLeftPx < rcTray.left)
                slotLeftToReport = rcTray.left;
            else if (overrideLeftPx > maxLeft)
                slotLeftToReport = maxLeft;
            else
                slotLeftToReport = overrideLeftPx;
        }
        InterlockedExchange(&sh->reserveWidthPx, static_cast<LONG>(w));
        InterlockedExchange(&sh->tmLeftPx, static_cast<LONG>(slotLeftToReport));
        InterlockedExchange(&sh->tmTopPx, static_cast<LONG>(rcWnd.top));
        InterlockedExchange(&sh->taskbarHwndLo, static_cast<LONG>(reinterpret_cast<ULONG_PTR>(hTaskbarShell) & 0xFFFFFFFFull));
        InterlockedExchange(&sh->taskbarHwndHi, static_cast<LONG>((reinterpret_cast<ULONG_PTR>(hTaskbarShell) >> 32) & 0xFFFFFFFFull));
        InterlockedExchange(&sh->slotSide, tmOnLeft ? 1 : 0);
        m_hasValidSlot = true;
    }
    else if (!m_hasValidSlot)
    {
        InterlockedExchange(&sh->enabled, 0);
        return;
    }

    InterlockedExchange(&sh->enabled, 1);
    m_wasEnabled = true;

    CheckDllAliveAndMaybeInject(trayPid);
}

void CWin11SlotReserve::Detach()
{
    m_wasEnabled = false;
    if (m_pView)
    {
        auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
        InterlockedExchange(&sh->tooltipVisible, 0);
        InterlockedIncrement(&sh->tooltipSeq);
        if (m_hWakeEvent)
            ::SetEvent(m_hWakeEvent);
    }
}

int CWin11SlotReserve::GetStartLeftScreen() const
{
    if (!m_pView || !m_wasEnabled)
        return 0;
    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    return static_cast<int>(InterlockedCompareExchange(&sh->startLeftScreen, 0, 0));
}

bool CWin11SlotReserve::IsNativeTooltipReady() const
{
    if (!m_pView || !m_wasEnabled)
        return false;
    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    if (InterlockedCompareExchange(&sh->magic, 0, 0) != TM_SHARED_MAGIC_LOCAL ||
        InterlockedCompareExchange(&sh->version, 0, 0) != TM_SHARED_VERSION_LOCAL)
        return false;
    if (InterlockedCompareExchange(&sh->dllStatus, 0, 0) != 2)
        return false;
    if (InterlockedCompareExchange(&sh->nativeTooltipReady, 0, 0) != 1)
        return false;
    if (m_lastDllHbTick == 0 || (::GetTickCount64() - m_lastDllHbTick) >= 2500)
        return false;
    return true;
}

void CWin11SlotReserve::UpdateNativeTooltip(bool visible, const std::wstring& text, const RECT& anchorRect)
{
    if (!m_pView)
        return;
    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    if (visible && !text.empty())
    {
        size_t copyLen = text.size();
        if (copyLen > 2047)
            copyLen = 2047;
        for (size_t i = 0; i < copyLen; ++i)
            sh->tooltipText[i] = text[i];
        sh->tooltipText[copyLen] = L'\0';
        InterlockedExchange(&sh->tooltipAnchorLeft, static_cast<LONG>(anchorRect.left));
        InterlockedExchange(&sh->tooltipAnchorTop, static_cast<LONG>(anchorRect.top));
        InterlockedExchange(&sh->tooltipAnchorWidth, static_cast<LONG>(anchorRect.right - anchorRect.left));
        InterlockedExchange(&sh->tooltipAnchorHeight, static_cast<LONG>(anchorRect.bottom - anchorRect.top));
        InterlockedExchange(&sh->tooltipVisible, 1);
    }
    else
    {
        InterlockedExchange(&sh->tooltipVisible, 0);
    }
    InterlockedIncrement(&sh->tooltipSeq);
    if (m_hWakeEvent)
        ::SetEvent(m_hWakeEvent);
}

void CWin11SlotReserve::Release()
{
    if (!m_wasEnabled)
        return;
    m_wasEnabled = false;
    if (!m_pView)
        return;

    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    InterlockedExchange(&sh->tooltipVisible, 0);
    InterlockedIncrement(&sh->tooltipSeq);
    InterlockedExchange(&sh->enabled, 0);
    InterlockedIncrement(&sh->tmHeartbeat);
    if (m_hWakeEvent)
        ::SetEvent(m_hWakeEvent);

    for (int i = 0; i < 30; ++i)
    {
        LONG st = InterlockedCompareExchange(&sh->dllStatus, 0, 0);
        if (st == 3)
            break;
        ::Sleep(50);
    }
}
