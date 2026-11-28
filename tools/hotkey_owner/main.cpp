// hotkey_owner: finds which program owns a global hotkey.
//   hotkey_owner.exe Alt+F12
// Windows has no API for this, so: hook WH_GETMESSAGE in every GUI process
// (64-bit, same integrity level), press the hotkey once, and see who receives
// WM_HOTKEY. The hook is removed straight after. Note: pressing the hotkey also
// triggers whatever that program does with it.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <string>
#include <cwctype>

static bool parse(const std::wstring &text, UINT *mods, UINT *vk) {
    *mods = 0; *vk = 0;
    size_t start = 0;
    while(start <= text.size()) {
        size_t end = text.find(L'+', start);
        if(end == std::wstring::npos) end = text.size();
        std::wstring part = text.substr(start, end - start);
        for(auto &c : part) c = (wchar_t)towlower(c);
        if(part == L"ctrl") *mods |= MOD_CONTROL;
        else if(part == L"alt") *mods |= MOD_ALT;
        else if(part == L"shift") *mods |= MOD_SHIFT;
        else if(part == L"win") *mods |= MOD_WIN;
        else if(part.size() >= 2 && part[0] == L'f') *vk = VK_F1 + _wtoi(part.c_str() + 1) - 1;
        else if(part.size() == 1) *vk = towupper(part[0]);
        start = end + 1;
    }
    return *vk != 0;
}

static void key(WORD vk, bool up) {
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof(in));
}

int wmain(int argc, wchar_t **argv) {
    UINT mods = 0, vk = 0;
    if(argc < 2 || !parse(argv[1], &mods, &vk)) {
        fwprintf(stderr, L"usage: hotkey_owner.exe Alt+F12\n");
        return 2;
    }

    // Free right now? Then nobody owns it.
    if(RegisterHotKey(nullptr, 1, mods, vk)) {
        UnregisterHotKey(nullptr, 1);
        wprintf(L"%s is not registered by any program.\n", argv[1]);
        return 0;
    }

    wchar_t dll_path[MAX_PATH];
    GetModuleFileNameW(nullptr, dll_path, MAX_PATH);
    wcscpy(wcsrchr(dll_path, L'\\') + 1, L"hotkey_owner_hook.dll");
    HMODULE dll = LoadLibraryW(dll_path);
    if(!dll) { fwprintf(stderr, L"cannot load %s\n", dll_path); return 1; }
    auto watch = (void(*)(UINT, UINT))GetProcAddress(dll, "Watch");
    auto result = (DWORD(*)(WCHAR*, int, HWND*))GetProcAddress(dll, "Result");
    auto proc = (HOOKPROC)GetProcAddress(dll, "GetMsgProc");
    watch(vk, mods);

    HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, proc, dll, 0);
    if(!hook) { fwprintf(stderr, L"SetWindowsHookEx failed (%lu)\n", GetLastError()); return 1; }
    Sleep(300);

    if(mods & MOD_CONTROL) key(VK_CONTROL, false);
    if(mods & MOD_ALT) key(VK_MENU, false);
    if(mods & MOD_SHIFT) key(VK_SHIFT, false);
    if(mods & MOD_WIN) key(VK_LWIN, false);
    key((WORD)vk, false);
    key((WORD)vk, true);
    if(mods & MOD_WIN) key(VK_LWIN, true);
    if(mods & MOD_SHIFT) key(VK_SHIFT, true);
    if(mods & MOD_ALT) key(VK_MENU, true);
    if(mods & MOD_CONTROL) key(VK_CONTROL, true);

    WCHAR path[MAX_PATH] = {};
    HWND hwnd = nullptr;
    DWORD pid = 0;
    for(int i = 0; i < 30 && !pid; ++i) {
        Sleep(100);
        pid = result(path, MAX_PATH, &hwnd);
    }
    UnhookWindowsHookEx(hook);
    // Nudge hooked processes so they release the DLL promptly.
    PostMessageW(HWND_BROADCAST, WM_NULL, 0, 0);

    if(!pid) {
        wprintf(L"%s is registered, but its owner didn't show up: it is probably running as administrator, is 32-bit, or ignores the key.\n", argv[1]);
        return 3;
    }
    wchar_t title[256] = {}, cls[128] = {};
    if(hwnd) {
        GetWindowTextW(hwnd, title, 256);
        GetClassNameW(hwnd, cls, 128);
    }
    wprintf(L"%s is owned by process %lu: %s\n", argv[1], pid, path);
    if(hwnd)
        wprintf(L"  window: \"%s\" (class %s)\n", title, cls);
    return 0;
}
