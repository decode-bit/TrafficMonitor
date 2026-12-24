#include <Windows.h>
#include <cstdio>
#include <cstdarg>

int main() {
    FILE* log = fopen("C:\\Users\\Public\\Documents\\tm_probe_inject_runner_v4.log", "wb");
    auto logf = [&](const char* fmt, ...) {
        if (!log) return;
        va_list args;
        va_start(args, fmt);
        vfprintf(log, fmt, args);
        va_end(args);
        fprintf(log, "\r\n");
        fflush(log);
    };
    logf("Runner v4 started (exported DllGetClassObject)");
    HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!hTray) { logf("No Shell_TrayWnd"); return 1; }
    DWORD pid = 0;
    GetWindowThreadProcessId(hTray, &pid);
    logf("Shell_TrayWnd initial PID = %lu", pid);

    const wchar_t* dllPath = L"C:\\Users\\Public\\Documents\\TMProbeTapV4.dll";
    if (GetFileAttributesW(dllPath) == INVALID_FILE_ATTRIBUTES) { logf("Missing DLL"); return 2; }

    HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
    if (!hProc) { logf("OpenProcess failed %lu", GetLastError()); return 3; }
    size_t sz = (wcslen(dllPath) + 1) * 2;
    LPVOID buf = VirtualAllocEx(hProc, nullptr, sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    SIZE_T w = 0;
    WriteProcessMemory(hProc, buf, dllPath, sz, &w);
    HANDLE ht = CreateRemoteThread(hProc, nullptr, 0, (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"), buf, 0, nullptr);
    if (!ht) { logf("RemoteThread fail %lu", GetLastError()); CloseHandle(hProc); return 4; }
    WaitForSingleObject(ht, 15000);
    DWORD ec = 0; GetExitCodeThread(ht, &ec);
    logf("LoadLibrary handle=0x%08lX", ec);
    CloseHandle(ht); VirtualFreeEx(hProc, buf, 0, MEM_RELEASE); CloseHandle(hProc);

    for (int s = 0; s < 45; ++s) {
        Sleep(1000);
        HWND hNow = FindWindowW(L"Shell_TrayWnd", nullptr);
        DWORD pidNow = 0; if (hNow) GetWindowThreadProcessId(hNow, &pidNow);
        if (pidNow != pid) { logf("WARNING PID changed at %ds: %lu -> %lu", s+1, pid, pidNow); break; }
        if (s % 5 == 4) logf("t=%ds explorer stable", s+1);
    }
    logf("Monitor done. RUNNER_ALL_DONE");
    fclose(log);
    return 0;
}