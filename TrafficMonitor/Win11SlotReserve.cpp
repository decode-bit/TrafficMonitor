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
        volatile LONG reserved0;
        volatile LONG reserved1;

        volatile LONG tmPid;
        volatile LONG enabled;
        volatile LONG reserveWidthPx;
        volatile LONG tmHeartbeat;
    };
#pragma pack(pop)

    const LONG TM_SHARED_MAGIC_LOCAL = 0x54524D53;
    const LONG TM_SHARED_VERSION_LOCAL = 1;
    std::atomic<long> g_injectingFlag{0};   // 文件级注入中标志：后台线程不持有 this，彻底避免窗口先析构导致的悬垂指针

}

CWin11SlotReserve::~CWin11SlotReserve()
{
    Release();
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
    std::wstring name = L"Local\\TMReserveShared_v1_S" + std::to_wstring(sid);

    HANDLE hMap = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(TMReserveSharedLocal), name.c_str());
    if (!hMap)
        return false;

    auto* p = reinterpret_cast<TMReserveSharedLocal*>(::MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(TMReserveSharedLocal)));
    if (!p)
    {
        ::CloseHandle(hMap);
        return false;
    }

    if (::GetLastError() != ERROR_ALREADY_EXISTS)
    {
        ::ZeroMemory(p, sizeof(TMReserveSharedLocal));
        InterlockedExchange(&p->version, TM_SHARED_VERSION_LOCAL);
        InterlockedExchange(&p->magic, TM_SHARED_MAGIC_LOCAL);
    }
    else if (p->magic != TM_SHARED_MAGIC_LOCAL || p->version != TM_SHARED_VERSION_LOCAL)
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

    // 检查同目录下是否有 TMTaskbarReserve.dll，没有则不注入（如用户只替换了 exe）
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
        // 异步执行注入，绝不阻塞 UI 线程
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

bool CWin11SlotReserve::Sync(bool enable, int windowWidthPx, HWND hTaskbar, int& outSlotLeftScreen)
{
    if (!enable || !hTaskbar || windowWidthPx <= 0)
    {
        if (m_wasEnabled)
        {
            if (m_pView)
            {
                auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
                InterlockedExchange(&sh->enabled, 0);
                InterlockedIncrement(&sh->tmHeartbeat);
            }
            m_wasEnabled = false;
        }
        return false;
    }

    if (!EnsureSharedMem())
        return false;

    auto* sh = reinterpret_cast<TMReserveSharedLocal*>(m_pView);
    DWORD trayPid = 0;
    ::GetWindowThreadProcessId(hTaskbar, &trayPid);

    InterlockedExchange(&sh->tmPid, static_cast<LONG>(::GetCurrentProcessId()));
    InterlockedExchange(&sh->reserveWidthPx, static_cast<LONG>(windowWidthPx));
    ULONGLONG now = ::GetTickCount64();
    if (now - m_lastHbWriteTick >= 300 || m_lastHbWriteTick == 0)
    {
        m_lastHbWriteTick = now;
        InterlockedIncrement(&sh->tmHeartbeat);
    }
    InterlockedExchange(&sh->enabled, 1);
    m_wasEnabled = true;

    bool dllAlive = CheckDllAliveAndMaybeInject(trayPid);
    LONG st = InterlockedCompareExchange(&sh->dllStatus, 0, 0);
    LONG expPid = InterlockedCompareExchange(&sh->explorerPid, 0, 0);

    if (dllAlive && expPid == static_cast<LONG>(trayPid) && st == 2)
    {
        LONG slotL = InterlockedCompareExchange(&sh->slotLeftScreen, 0, 0);
        if (slotL > 0)
        {
            outSlotLeftScreen = static_cast<int>(slotL);
            return true;
        }
    }
    return false;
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

    // 最多等待 1.2 秒确认 explorer 内模块已还原 Margin，保证退出/关开关后任务栏立刻恢复满宽
    for (int i = 0; i < 24; ++i)
    {
        LONG st = InterlockedCompareExchange(&sh->dllStatus, 0, 0);
        if (st == 3)
            break;
        ::Sleep(50);
    }
}
