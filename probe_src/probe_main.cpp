#include <Windows.h>
#include <objbase.h>
#include <string>
#include <iostream>

using PFN_IXDE = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

static const CLSID CLSID_TMProbeTap =
    {0x7f3a9b21, 0x4c6d, 0x4e8f, {0x9a, 0x1b, 0x2c, 0x3d, 0x4e, 0x5f, 0x60, 0x71}};

// 单独函数内只使用 POD 类型，规避 C2712（__try 不能出现在含 C++ 析构对象的函数中）
static HRESULT SafeCallIxde(PFN_IXDE fn, const wchar_t* conn, DWORD pid, const wchar_t* dllPath, const wchar_t* logPath) {
    HRESULT hr = E_FAIL;
    __try {
        hr = fn(conn, pid, L"", dllPath, CLSID_TMProbeTap, logPath);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hr = static_cast<HRESULT>(0xE0000001);
    }
    return hr;
}

int wmain() {
    std::wstring logPath = L"C:\\Users\\Public\\Documents\\tm_probe_result.txt";
    DeleteFileW(logPath.c_str());

    HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!hTray) {
        std::wcout << L"找不到 Shell_TrayWnd" << std::endl;
        return 1;
    }
    DWORD explorerPid = 0;
    GetWindowThreadProcessId(hTray, &explorerPid);
    std::wcout << L"Shell_TrayWnd PID = " << explorerPid << std::endl;

    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir(exePath);
    size_t pos = dir.find_last_of(L'\\');
    if (pos != std::wstring::npos) dir = dir.substr(0, pos + 1);
    std::wstring dllPath = dir + L"TMProbeTap.dll";
    if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wcout << L"找不到 TAP DLL: " << dllPath << std::endl;
        return 2;
    }

    std::wstring clsidKey = L"Software\\Classes\\CLSID\\{7F3A9B21-4C6D-4E8F-9A1B-2C3D4E5F6071}";
    std::wstring inprocKey = clsidKey + L"\\InprocServer32";
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, inprocKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(hKey, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(dllPath.c_str()), static_cast<DWORD>((dllPath.size() + 1) * sizeof(wchar_t)));
        std::wstring tm = L"Both";
        RegSetValueExW(hKey, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(tm.c_str()), static_cast<DWORD>(tm.size() * sizeof(wchar_t) + sizeof(wchar_t)));
        RegCloseKey(hKey);
        std::wcout << L"HKCU InprocServer32 临时注册成功" << std::endl;
    } else {
        std::wcout << L"HKCU 注册失败！" << std::endl;
    }

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wcout << L"CoInitializeEx hr=" << std::hex << hrCo << std::dec << std::endl;

    HMODULE wux = LoadLibraryExW(L"C:\\Windows\\System32\\Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux) {
        std::wcout << L"无法加载 Windows.UI.Xaml.dll" << std::endl;
        return 3;
    }
    auto ixde = reinterpret_cast<PFN_IXDE>(GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) {
        std::wcout << L"找不到导出函数 InitializeXamlDiagnosticsEx" << std::endl;
        return 4;
    }

    int nonNotFoundCount = 0;
    const wchar_t* prefixes[2] = { L"VisualDiagConnection", L"WinUIVisualDiagConnection" };
    for (int p = 0; p < 2; ++p) {
        for (int i = 0; i <= 40; ++i) {
            wchar_t conn[128]{};
            swprintf_s(conn, L"%s%d", prefixes[p], i);
            HRESULT hr = SafeCallIxde(ixde, conn, explorerPid, dllPath.c_str(), logPath.c_str());
            unsigned int uhr = static_cast<unsigned int>(hr);
            if (uhr != 0x80070002) {
                wchar_t line[256]{};
                swprintf_s(line, L"端点 %-28s -> hr=0x%08X", conn, uhr);
                std::wcout << line << std::endl;
                nonNotFoundCount++;
            }
            Sleep(80);
        }
    }

    std::wcout << L"非 NOT_FOUND 的端点数: " << nonNotFoundCount << L"，等待25秒供侦察线程写出完整树结构..." << std::endl;
    Sleep(25000);

    RegDeleteTreeW(HKEY_CURRENT_USER, inprocKey.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, clsidKey.c_str());
    std::wcout << L"HKCU 临时注册表已清理" << std::endl;
    std::wcout << L"RUNNER_ALL_DONE" << std::endl;
    return 0;
}