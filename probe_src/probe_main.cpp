#include <Windows.h>
#include <cstdio>
#include <cstdarg>
#include <string>

int main() {
    FILE* log = fopen("C:\\Users\\Public\\Documents\\tm_probe_inject_runner.log", "wb");
    auto logf = [&](const char* fmt, ...) {
        if (!log) return;
        va_list args;
        va_start(args, fmt);
        vfprintf(log, fmt, args);
        va_end(args);
        fprintf(log, "\r\n");
        fflush(log);
    };
    logf("Runner v2 started (CreateRemoteThread LoadLibraryW)");

    HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!hTray) { logf("No Shell_TrayWnd"); return 1; }
    DWORD pid = 0;
    GetWindowThreadProcessId(hTray, &pid);
    logf("Shell_TrayWnd PID = %lu", pid);

    const wchar_t* dllPath = L"C:\\Users\\Public\\Documents\\TMProbeTapR.dll";
    if (GetFileAttributesW(dllPath) == INVALID_FILE_ATTRIBUTES) {
        logf("Missing TMProbeTapR.dll");
        return 2;
    }

    HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
    if (!hProc) {
        logf("OpenProcess failed err=%lu", GetLastError());
        return 3;
    }
    size_t sizeBytes = (wcslen(dllPath) + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, sizeBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        logf("VirtualAllocEx failed err=%lu", GetLastError());
        CloseHandle(hProc);
        return 4;
    }
    SIZE_T written = 0;
    WriteProcessMemory(hProc, remoteBuf, dllPath, sizeBytes, &written);

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    LPTHREAD_START_ROUTINE fnLoad = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(k32, "LoadLibraryW"));
    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, fnLoad, remoteBuf, 0, nullptr);
    if (!hThread) {
        logf("CreateRemoteThread failed err=%lu", GetLastError());
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        return 5;
    }
    WaitForSingleObject(hThread, 15000);
    DWORD exitCode = 0;
    GetExitCodeThread(hThread, &exitCode);
    logf("Remote LoadLibraryW exitCode(module handle)=0x%08lX", exitCode);
    CloseHandle(hThread);
    VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    CloseHandle(hProc);

    logf("Sleeping 35s for recon to finish...");
    Sleep(35000);
    logf("RUNNER_ALL_DONE");
    if (log) fclose(log);
    return 0;
}