#include <Windows.h>
#include <cstdio>
int main() {
    FILE* log = fopen("C:\\Users\\Public\\Documents\\tm_probe_inject_runner_v9.log", "wb");
    HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD pid = 0; if (hTray) GetWindowThreadProcessId(hTray, &pid);
    if (log) { fprintf(log, "Runner v9 start, initial tray PID=%lu\r\n", pid); fflush(log); }
    const wchar_t* dllPath = L"C:\\Users\\Public\\Documents\\TMProbeTapV9.dll";
    HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
    if (!hProc) { if (log) { fprintf(log, "OpenProcess err %lu\r\n", GetLastError()); fclose(log); } return 3; }
    size_t sz = (wcslen(dllPath) + 1) * 2;
    LPVOID buf = VirtualAllocEx(hProc, nullptr, sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    SIZE_T w = 0; WriteProcessMemory(hProc, buf, dllPath, sz, &w);
    HANDLE ht = CreateRemoteThread(hProc, nullptr, 0, (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"), buf, 0, nullptr);
    if (ht) { WaitForSingleObject(ht, 15000); CloseHandle(ht); }
    if (log) { fprintf(log, "LoadLibrary done\r\n"); fflush(log); }
    VirtualFreeEx(hProc, buf, 0, MEM_RELEASE); CloseHandle(hProc);
    for (int s = 0; s < 50; ++s) {
        Sleep(1000);
        HWND hNow = FindWindowW(L"Shell_TrayWnd", nullptr);
        DWORD pn = 0; if (hNow) GetWindowThreadProcessId(hNow, &pn);
        if (pn != pid) { if (log) fprintf(log, "EXPLORER CRASHED at %ds\r\n", s+1); break; }
    }
    if (log) { fprintf(log, "RUNNER_V9_DONE\r\n"); fclose(log); }
    return 0;
}