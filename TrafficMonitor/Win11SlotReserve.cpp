#include "stdafx.h"
#include "Win11SlotReserve.h"
#include <atomic>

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
    };
#pragma pack(pop)

    const LONG TM_SHARED_MAGIC_LOCAL = 0x54524D53;
    const LONG TM_SHARED_VERSION_LOCAL = 3;
    std::atomic<long> g_injectingFlag{0};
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
}

bool CWin11SlotReserve::EnsureSharedMem()
{
    if (m_pView && m_hMap)
        return true;

    DWORD sid = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
    std::wstring name = L"Local\\TMReserveShared_v3_S" + std::to_wstring(sid);

    HANDLE hMap = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(TMReserveSharedLocal), name.c_str());
    DWORD createErr = ::GetLastError();   // 必须在 CreateFileMappingW 后立刻保存，避免后续调用覆盖 GetLastError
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
    if (alive)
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

    ULONGLONG now = ::GetTickCount64();
    if (now - m_lastInjectTick >= 5000)
    {
        long expected = 0;
        if (!g_injectingFlag.compare_exchange_strong(expected, 1))
            return false;
        m_lastInjectTick = now;
        struct Param { std::wstring path; DWORD pid; };
        auto* p = new Param{ dllPath, trayPid };
        HANDLE hJob = ::CreateThread(nullptr, 0, [](LPVOID raw) -> DWORD {
            auto* pp = reinterpret_cast<Param*>(raw);
            std::wstring path = pp->path;
            DWORD pid = pp->pid;
            delete pp;

            HANDLE hProc = ::OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
            if (hProc)
            {
                size_t bytes = (path.size() + 1) * sizeof(wchar_t);
                LPVOID buf = ::VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (buf)
                {
                    SIZE_T wr = 0;
                    if (::WriteProcessMemory(hProc, buf, path.c_str(), bytes, &wr))
                    {
                        auto fnLoad = reinterpret_cast<LPTHREAD_START_ROUTINE>(::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
                        if (fnLoad)
                        {
                            HANDLE ht = ::CreateRemoteThread(hProc, nullptr, 0, fnLoad, buf, 0, nullptr);
                            if (ht) { ::WaitForSingleObject(ht, 10000); ::CloseHandle(ht); }
                        }
                    }
                    ::VirtualFreeEx(hProc, buf, 0, MEM_RELEASE);
                }
                ::CloseHandle(hProc);
            }
            g_injectingFlag.store(0);
            return 0;
        }, p, 0, nullptr);
        if (hJob)
            ::CloseHandle(hJob);
        else
            g_injectingFlag.store(0);
    }
    return false;
}

void CWin11SlotReserve::Sync(bool enable, HWND hwndTmWnd, HWND hTaskbarShell)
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
    // 只有 TM 窗口确实处于目标任务栏矩形内时才认为落位有效；重建过程中未落位的临时坐标绝不传给模块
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
        InterlockedExchange(&sh->reserveWidthPx, static_cast<LONG>(w));
        InterlockedExchange(&sh->tmLeftPx, static_cast<LONG>(rcWnd.left));
        InterlockedExchange(&sh->tmTopPx, static_cast<LONG>(rcWnd.top));
        InterlockedExchange(&sh->taskbarHwndLo, static_cast<LONG>(reinterpret_cast<ULONG_PTR>(hTaskbarShell) & 0xFFFFFFFFull));
        InterlockedExchange(&sh->taskbarHwndHi, static_cast<LONG>((reinterpret_cast<ULONG_PTR>(hTaskbarShell) >> 32) & 0xFFFFFFFFull));
        m_hasValidSlot = true;
    }
    else if (!m_hasValidSlot)
    {
        // 窗口尚未落位且从未有过合法槽位坐标：暂不开预留，等下一次周期窗口落位后再开启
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
}

void CWin11SlotReserve::Release()
{
    if (!m_wasEnabled)
        return;
    m_wasEnabled = false;
    if (!m_pView)
        return;

    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    InterlockedExchange(&sh->enabled, 0);
    InterlockedIncrement(&sh->tmHeartbeat);

    // 最多等待 1.5 秒确认 explorer 内模块已还原排布属性
    for (int i = 0; i < 30; ++i)
    {
        LONG st = InterlockedCompareExchange(&sh->dllStatus, 0, 0);
        if (st == 3)
            break;
        ::Sleep(50);
    }
}