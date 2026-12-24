#include <Windows.h>
#include <objbase.h>
#include <cstdio>
#include <string>
#include <cwchar>

using PFN_IXDE = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

static const CLSID CLSID_TMProbeTap =
    {0x7f3a9b21, 0x4c6d, 0x4e8f, {0x9a, 0x1b, 0x2c, 0x3d, 0x4e, 0x5f, 0x60, 0x71}};

static FILE* g_log = nullptr;
static void WriteAscii(const char* s) {
    if (g_log) { fprintf(g_log, "%s\r\n", s); fflush(g_log); }
}

static HRESULT SafeCallIxde(PFN_IXDE fn, const wchar_t* conn, DWORD pid, const wchar_t* dllPath, const wchar_t* logPath) {
    HRESULT hr = E_FAIL;
    __try {
        hr = fn(conn, pid, L"", dllPath, CLSID_TMProbeTap, logPath);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hr = static_cast<HRESULT>(0xE0000001);
    }
    return hr;
}

int main() {
    g_log = fopen("C:\\Users\\Public\\Documents\\tm_probe_runner.log", "wb");
    WriteAscii("Runner started (ASCII log)");

    HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!hTray) { WriteAscii("No Shell_TrayWnd"); return 1; }
    DWORD explorerPid = 0;
    GetWindowThreadProcessId(hTray, &explorerPid);
    if (g_log) { fprintf(g_log, "Shell_TrayWnd PID = %lu\r\n", explorerPid); fflush(g_log); }

    // 使用 Public Documents 下的短路径副本
    const wchar_t* dllPath = L"C:\\Users\\Public\\Documents\\TMProbeTap.dll";
    if (GetFileAttributesW(dllPath) == INVALID_FILE_ATTRIBUTES) {
        WriteAscii("Missing C:\\Users\\Public\\Documents\\TMProbeTap.dll");
        return 2;
    }
    const wchar_t* resultPath = L"C:\\Users\\Public\\Documents\\tm_probe_result.txt";

    std::wstring clsidKey = L"Software\\Classes\\CLSID\\{7F3A9B21-4C6D-4E8F-9A1B-2C3D4E5F6071}";
    std::wstring inprocKey = clsidKey + L"\\InprocServer32";
    HKEY hKey = nullptr;
    LSTATUS lrc = RegCreateKeyExW(HKEY_CURRENT_USER, inprocKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr);
    if (lrc == ERROR_SUCCESS) {
        RegSetValueExW(hKey, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(dllPath), static_cast<DWORD>((wcslen(dllPath) + 1) * sizeof(wchar_t)));
        std::wstring tm = L"Both";
        RegSetValueExW(hKey, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(tm.c_str()), static_cast<DWORD>((tm.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hKey);
        WriteAscii("HKCU InprocServer32 registered OK");
    } else {
        if (g_log) { fprintf(g_log, "RegCreateKeyExW failed lrc=%ld\r\n", lrc); fflush(g_log); }
    }

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (g_log) { fprintf(g_log, "CoInitializeEx hr=0x%08X\r\n", (unsigned int)hrCo); fflush(g_log); }

    HMODULE wux = LoadLibraryExW(L"C:\\Windows\\System32\\Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux) {
        if (g_log) { fprintf(g_log, "LoadLibrary wux failed err=%lu\r\n", GetLastError()); fflush(g_log); }
        return 3;
    }
    auto ixde = reinterpret_cast<PFN_IXDE>(GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) { WriteAscii("No ixde export"); return 4; }

    int nonNotFoundCount = 0;
    const wchar_t* prefixes[2] = { L"VisualDiagConnection", L"WinUIVisualDiagConnection" };
    for (int p = 0; p < 2; ++p) {
        for (int i = 0; i <= 40; ++i) {
            wchar_t conn[128]{};
            swprintf_s(conn, L"%s%d", prefixes[p], i);
            HRESULT hr = SafeCallIxde(ixde, conn, explorerPid, dllPath, resultPath);
            unsigned int uhr = static_cast<unsigned int>(hr);
            if (uhr != 0x80070002) {
                if (g_log) {
                    fprintf(g_log, "Endpoint [%ls] -> hr=0x%08X\r\n", conn, uhr);
                    fflush(g_log);
                }
                nonNotFoundCount++;
            }
            Sleep(80);
        }
    }

    if (g_log) {
        fprintf(g_log, "Non-NOTFOUND count = %d, sleeping 30s...\r\n", nonNotFoundCount);
        fflush(g_log);
    }
    Sleep(30000);

    RegDeleteTreeW(HKEY_CURRENT_USER, inprocKey.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, clsidKey.c_str());
    WriteAscii("Registry cleaned. RUNNER_ALL_DONE");
    if (g_log) fclose(g_log);
    return 0;
}