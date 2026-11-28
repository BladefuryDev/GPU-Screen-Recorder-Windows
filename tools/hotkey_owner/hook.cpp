// hotkey_owner hook DLL: loaded into GUI processes by a WH_GETMESSAGE hook and
// records which process receives WM_HOTKEY for the watched key.
// The result lives in a shared data section, visible to every process that has
// this DLL loaded (including hotkey_owner.exe).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#pragma section(".shared", read, write, shared)
__declspec(allocate(".shared")) volatile UINT g_vk = 0;
__declspec(allocate(".shared")) volatile UINT g_mods = 0;
__declspec(allocate(".shared")) volatile LONG g_hits = 0;
__declspec(allocate(".shared")) volatile DWORD g_pid = 0;
__declspec(allocate(".shared")) volatile ULONG_PTR g_hwnd = 0;
__declspec(allocate(".shared")) WCHAR g_path[MAX_PATH] = {};

extern "C" __declspec(dllexport) LRESULT CALLBACK GetMsgProc(int code, WPARAM wp, LPARAM lp) {
    if(code == HC_ACTION && wp == PM_REMOVE) {
        const MSG *m = (const MSG*)lp;
        if(m->message == WM_HOTKEY && HIWORD(m->lParam) == g_vk && (LOWORD(m->lParam) & 0xF) == g_mods) {
            if(InterlockedIncrement(&g_hits) == 1) {
                g_pid = GetCurrentProcessId();
                g_hwnd = (ULONG_PTR)m->hwnd;
                GetModuleFileNameW(nullptr, g_path, MAX_PATH);
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

extern "C" __declspec(dllexport) void Watch(UINT vk, UINT mods) {
    g_vk = vk;
    g_mods = mods;
    g_hits = 0;
    g_pid = 0;
    g_hwnd = 0;
    g_path[0] = 0;
}

extern "C" __declspec(dllexport) DWORD Result(WCHAR *path, int path_len, HWND *hwnd) {
    if(g_hits == 0)
        return 0;
    lstrcpynW(path, g_path, path_len);
    *hwnd = (HWND)g_hwnd;
    return g_pid;
}
