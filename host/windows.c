#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>
#include <shellapi.h>
#include <stdlib.h>

#include "host.h"

#define WM_ICON (WM_APP + 1)
#define OWN_EVENT 0x4c554e47 // marks what this program types
#define MAX_EVENTS 64
#define MAX_FORMATS 32
#define PASTE_MS 300 // an app reads the clipboard when it gets to the key

// Switchblade puts each command in a job object that kills whatever the command leaves behind, and
// a normal child joins that job. A child whose parent is the desktop shell joins the shell's job.
int32_t lungo_start_session(void) {
    wchar_t program[MAX_PATH], command[MAX_PATH + 16];
    DWORD len = GetModuleFileNameW(NULL, program, MAX_PATH);
    if (len == 0 || len == MAX_PATH) return 0;
    wsprintfW(command, L"\"%s\" session", program);

    DWORD shell_id = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shell_id);
    HANDLE shell = shell_id ? OpenProcess(PROCESS_CREATE_PROCESS, FALSE, shell_id) : NULL;
    if (!shell) return 0;
    _Alignas(16) char room[256];
    SIZE_T size = sizeof room;
    STARTUPINFOEXW start = {.StartupInfo.cb = sizeof start, .lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room};
    PROCESS_INFORMATION child;
    // With a hidden console, the programs that snippets run do not open a window of their own.
    BOOL ok = InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &size) &&
              UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &shell, sizeof shell, NULL, NULL) &&
              CreateProcessW(program, command, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP | EXTENDED_STARTUPINFO_PRESENT,
                             NULL, NULL, &start.StartupInfo, &child);
    if (ok) {
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
    CloseHandle(shell);
    return ok;
}

// ---- What the user does

// `what` is an Event, or 1 for the UTF-16 unit in `unit`.
static struct { int32_t what; wchar_t unit; } events[MAX_EVENTS];
static int first_event, event_count;

static void happened(int32_t what, wchar_t unit) {
    if (event_count == MAX_EVENTS) { // too much to follow
        event_count = 0;
        what = MOVED;
    }
    int at = (first_event + event_count++) % MAX_EVENTS;
    events[at].what = what;
    events[at].unit = unit;
}

static bool down(int key) { return GetAsyncKeyState(key) & 0x8000; }

static bool is_modifier(UINT key) {
    switch (key) {
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: case VK_MENU: case VK_LMENU:
        case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL: case VK_NUMLOCK: case VK_SCROLL:
            return true;
        default:
            return false;
    }
}

// The modifier keys at the key press that on_key reads. That may have waited in the queue, so asking Windows
// what is down now would be too late.
static bool held[256];

static void look_at_modifiers(void) {
    static const int keys[] = {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN};
    for (size_t i = 0; i < ARRAYSIZE(keys); i++) held[keys[i]] = down(keys[i]);
}

static void follow_modifier(const RAWKEYBOARD *raw) {
    bool right = raw->Flags & RI_KEY_E0;
    UINT key = raw->VKey;
    if (key == VK_SHIFT) key = raw->MakeCode == 0x36 ? VK_RSHIFT : VK_LSHIFT;
    else if (key == VK_CONTROL) key = right ? VK_RCONTROL : VK_LCONTROL;
    else if (key == VK_MENU) key = right ? VK_RMENU : VK_LMENU;
    held[key & 0xff] = !(raw->Flags & RI_KEY_BREAK);
}

static void on_key(const RAWKEYBOARD *raw) {
    if (raw->ExtraInformation == OWN_EVENT || raw->VKey == 0xff) return;
    if (is_modifier(raw->VKey)) {
        follow_modifier(raw);
        return;
    }
    if (raw->Flags & RI_KEY_BREAK) return;
    bool shift = held[VK_LSHIFT] || held[VK_RSHIFT], control = held[VK_LCONTROL] || held[VK_RCONTROL], alt = held[VK_LMENU] || held[VK_RMENU];
    // Ctrl and Alt together are AltGr, which types characters.
    if (held[VK_LWIN] || held[VK_RWIN] || control != alt) {
        happened(MOVED, 0);
        return;
    }
    if (raw->VKey == VK_BACK) {
        happened(BACKSPACE, 0);
        return;
    }
    UINT unit;
    if (raw->VKey == VK_PACKET) unit = raw->MakeCode; // a program or a touch keyboard typed this character
    else {
        BYTE keys[256] = {0};
        keys[VK_SHIFT] = shift ? 0x80 : 0;
        keys[VK_CONTROL] = control ? 0x80 : 0;
        keys[VK_MENU] = alt ? 0x80 : 0;
        keys[VK_CAPITAL] = GetKeyState(VK_CAPITAL) & 1;
        keys[VK_NUMLOCK] = GetKeyState(VK_NUMLOCK) & 1;
        wchar_t typed[8];
        HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), NULL));
        // Flag 4 leaves the state of dead keys alone, which the app in front still needs.
        int count = ToUnicodeEx(raw->VKey, raw->MakeCode, keys, typed, ARRAYSIZE(typed), 4, layout);
        if (count < 0) return; // a dead key
        if (count == 0) {
            happened(MOVED, 0);
            return;
        }
        for (int i = 0; i < count - 1; i++) happened(1, typed[i]);
        unit = typed[count - 1];
    }
    if (unit < 0x20 || unit == 0x7f) happened(MOVED, 0);
    else happened(1, (wchar_t)unit);
}

// ---- The icon

static struct {
    HWND window;
    NOTIFYICONDATAW data;
    wchar_t status[256];
    UINT taskbar_created;
} icon;

// A text cursor, or an exclamation mark.
static HICON draw_icon(bool warn) {
    int size = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    BITMAPV5HEADER header = {.bV5Size = sizeof header, .bV5Width = size, .bV5Height = -size, .bV5Planes = 1,
                             .bV5BitCount = 32, .bV5Compression = BI_BITFIELDS, .bV5RedMask = 0xff0000,
                             .bV5GreenMask = 0xff00, .bV5BlueMask = 0xff, .bV5AlphaMask = 0xff000000};
    uint32_t *pixels = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP image = CreateDIBSection(dc, (BITMAPINFO *)&header, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!image) return NULL;
    for (int i = 0; i < size * size; i++) {
        float px = ((float)(i % size) + 0.5f) / (float)size, py = ((float)(i / size) + 0.5f) / (float)size;
        bool stem = px > 0.42f && px < 0.58f;
        bool on = warn ? stem && ((py > 0.1f && py < 0.65f) || (py > 0.75f && py < 0.92f))
                       : (stem && py > 0.08f && py < 0.92f) || (px > 0.25f && px < 0.75f && (py < 0.2f || py > 0.8f) && py > 0.06f && py < 0.94f);
        pixels[i] = on ? 0xfff5a524 : 0; // amber shows on light and dark taskbars
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    HICON made = CreateIconIndirect(&(ICONINFO){.fIcon = TRUE, .hbmMask = mask, .hbmColor = image});
    DeleteObject(mask);
    DeleteObject(image);
    return made;
}

static LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_INPUT) {
        RAWINPUT input;
        UINT size = sizeof input;
        if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1) {
            if (input.header.dwType == RIM_TYPEKEYBOARD) on_key(&input.data.keyboard);
            else if (input.header.dwType == RIM_TYPEMOUSE &&
                     input.data.mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN))
                happened(MOVED, 0);
        }
        return DefWindowProcW(window, msg, w, l); // frees the input
    }
    if (msg == WM_CLOSE || (msg == WM_ENDSESSION && w)) { // for example from taskkill
        happened(TURN_OFF, 0);
        return 0;
    }
    if (msg == icon.taskbar_created && msg != 0) Shell_NotifyIconW(NIM_ADD, &icon.data); // Explorer restarted
    if (msg == WM_ICON && (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_RBUTTONUP)) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, icon.data.szTip);
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        AppendMenuW(menu, MF_STRING, (UINT_PTR)-EDIT, L"Edit snippets");
        AppendMenuW(menu, MF_STRING, (UINT_PTR)-TURN_OFF, L"Turn off text expansion");
        POINT mouse;
        GetCursorPos(&mouse);
        SetForegroundWindow(window); // without this, the menu stays open when the user clicks elsewhere
        int choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, mouse.x, mouse.y, 0, window, NULL);
        DestroyMenu(menu);
        if (choice) happened(-choice, 0);
        return 0;
    }
    return DefWindowProcW(window, msg, w, l);
}

static void CALLBACK on_foreground(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object, LONG child, DWORD thread, DWORD time) {
    (void)hook, (void)event, (void)window, (void)object, (void)child, (void)thread, (void)time;
    look_at_modifiers(); // Windows does not tell what happened on the lock screen
    happened(MOVED, 0);
}

int32_t lungo_start(int32_t ask) {
    (void)ask;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW class = {.lpfnWndProc = window_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"SwitchbladeLungo"};
    RegisterClassW(&class);
    icon.window = CreateWindowExW(0, class.lpszClassName, L"Lungo", WS_POPUP, 0, 0, 1, 1, NULL, NULL, class.hInstance, NULL);
    if (!icon.window) return NO_DESKTOP;
    // Raw input arrives as messages. A keyboard hook would hold up every key while a snippet runs a program.
    RAWINPUTDEVICE devices[] = {{1, 6, RIDEV_INPUTSINK, icon.window}, {1, 2, RIDEV_INPUTSINK, icon.window}};
    if (!RegisterRawInputDevices(devices, 2, sizeof *devices)) return NOT_POSSIBLE;
    SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, on_foreground, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    look_at_modifiers();
    icon.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    icon.data = (NOTIFYICONDATAW){.cbSize = sizeof icon.data, .hWnd = icon.window, .uID = 1,
                                  .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP, .uCallbackMessage = WM_ICON};
    return LISTENING;
}

static wchar_t *to_wide(const uint8_t *text, size_t len, int *units) {
    *units = len ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, NULL, 0) : 0;
    wchar_t *wide = calloc((size_t)*units + 1, sizeof *wide);
    if (wide && *units) MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, wide, *units);
    return wide;
}

void lungo_status(const uint8_t *text, size_t len, int32_t warn) {
    int units;
    wchar_t *wide = to_wide(text, len, &units);
    if (!wide) return;
    HICON before = icon.data.hIcon;
    icon.data.hIcon = draw_icon(warn);
    lstrcpynW(icon.data.szTip, wide, ARRAYSIZE(icon.data.szTip));
    if (!Shell_NotifyIconW(NIM_MODIFY, &icon.data)) Shell_NotifyIconW(NIM_ADD, &icon.data);
    if (before) DestroyIcon(before);
    free(wide);
}

static void remove_icon(void) { Shell_NotifyIconW(NIM_DELETE, &icon.data); } // Windows keeps the icon of a process that ends without this

int32_t lungo_wait(uint32_t ms, uint8_t *text, size_t cap) {
    static bool will_remove;
    if (!will_remove) will_remove = atexit(remove_icon) == 0;
    ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (event_count) break;
        ULONGLONG now = GetTickCount64();
        if (now >= end) return TIME_PASSED;
        MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)(end - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    wchar_t units[2] = {events[first_event].unit};
    int32_t what = events[first_event].what;
    int count = 1;
    if (what == 1 && IS_HIGH_SURROGATE(units[0]) && event_count > 1) {
        int next = (first_event + 1) % MAX_EVENTS;
        if (events[next].what == 1 && IS_LOW_SURROGATE(events[next].unit)) units[count++] = events[next].unit;
    }
    first_event = (first_event + count) % MAX_EVENTS;
    event_count -= count;
    if (what != 1) return what;
    return WideCharToMultiByte(CP_UTF8, 0, units, count, (char *)text, (int)cap, NULL, NULL);
}

// ---- Typing

// Waits a moment until no modifier key is down, because it would change what this program types.
static bool hands_off(void) {
    static const int modifiers[] = {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN};
    for (int i = 0; i < 200; i++) {
        bool any = false;
        for (size_t m = 0; m < ARRAYSIZE(modifiers); m++) any |= down(modifiers[m]);
        if (!any) return true;
        Sleep(5);
    }
    return false;
}

static bool send_key(WORD key, WORD unit, DWORD flags) {
    INPUT input = {.type = INPUT_KEYBOARD, .ki = {.wVk = key, .wScan = unit, .dwFlags = flags, .dwExtraInfo = OWN_EVENT}};
    if (key) input.ki.wScan = (WORD)MapVirtualKeyW(key, MAPVK_VK_TO_VSC);
    return SendInput(1, &input, sizeof input) == 1;
}

static bool press(WORD key, DWORD flags) { return send_key(key, 0, flags) && send_key(key, 0, flags | KEYEVENTF_KEYUP); }

static bool open_clipboard(void) {
    for (int i = 0; i < 20; i++) { // another program may have it open
        if (OpenClipboard(icon.window)) return true;
        Sleep(10);
    }
    return false;
}

static HGLOBAL copy_memory(const void *data, SIZE_T size) {
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    void *to = memory ? GlobalLock(memory) : NULL;
    if (!to) return NULL;
    memcpy(to, data, size);
    GlobalUnlock(memory);
    return memory;
}

static bool is_memory(UINT format) {
    // These hold other kinds of handles. Windows makes the first two again from the formats that are memory.
    return format != CF_BITMAP && format != CF_PALETTE && format != CF_ENHMETAFILE && format != CF_METAFILEPICT && format != CF_OWNERDISPLAY &&
           !(format >= CF_DSPTEXT && format <= CF_DSPENHMETAFILE) && !(format >= CF_PRIVATEFIRST && format <= CF_GDIOBJLAST);
}

static struct { UINT format; HGLOBAL data; } before[MAX_FORMATS];
static int before_count;
static DWORD our_clipboard;

// Puts `text` on the clipboard, and keeps what was there. False, and nothing changed, when that is not possible.
static bool lend_clipboard(const wchar_t *text, int units) {
    wchar_t *lines = calloc((size_t)units * 2 + 1, sizeof *lines);
    if (!lines) return false;
    int count = 0;
    for (int i = 0; i < units; i++) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) lines[count++] = '\r'; // what Windows apps expect
        lines[count++] = text[i];
    }
    if (!open_clipboard()) {
        free(lines);
        return false;
    }
    before_count = 0;
    for (UINT format = 0; (format = EnumClipboardFormats(format)) && before_count < MAX_FORMATS;) {
        HANDLE data = is_memory(format) ? GetClipboardData(format) : NULL;
        const void *from = data ? GlobalLock(data) : NULL;
        if (!from) continue;
        HGLOBAL copy = copy_memory(from, GlobalSize(data));
        GlobalUnlock(data);
        if (!copy) continue;
        before[before_count].format = format;
        before[before_count++].data = copy;
    }
    EmptyClipboard();
    SetClipboardData(CF_UNICODETEXT, copy_memory(lines, ((SIZE_T)count + 1) * sizeof *lines));
    free(lines);
    // Keeps the text out of clipboard histories.
    SetClipboardData(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), copy_memory(&(DWORD){0}, sizeof(DWORD)));
    CloseClipboard();
    our_clipboard = GetClipboardSequenceNumber();
    return true;
}

static void return_clipboard(void) {
    // Someone may have copied something in the meantime.
    bool ours = GetClipboardSequenceNumber() == our_clipboard && open_clipboard();
    if (ours) EmptyClipboard();
    for (int i = 0; i < before_count; i++) {
        if (!ours || !SetClipboardData(before[i].format, before[i].data)) GlobalFree(before[i].data);
    }
    if (ours) CloseClipboard();
    before_count = 0;
}

static bool type(const wchar_t *text, int units) {
    bool ok = true;
    for (int i = 0; i < units && ok; i++) {
        if (text[i] == '\n') ok = press(VK_RETURN, 0);
        else if (text[i] != '\r') ok = send_key(0, text[i], KEYEVENTF_UNICODE) && send_key(0, text[i], KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
    }
    return ok;
}

int32_t lungo_insert(uint32_t erase, const uint8_t *text, size_t len, uint32_t back, int32_t paste, uint8_t *since, size_t cap, size_t since_len) {
    int units;
    wchar_t *wide = to_wide(text, len, &units);
    if (!wide) return NOT_TAKEN;
    bool pasting = paste && lend_clipboard(wide, units);
    bool go = hands_off() && lungo_catch_up(since, cap, &since_len), ok = go;
    if (go) {
        erase += lungo_count(since, since_len);
        for (uint32_t i = 0; i < erase && ok; i++) ok = press(VK_BACK, 0);
        if (ok && pasting) {
            ok = send_key(VK_CONTROL, 0, 0) && press('V', 0);
            send_key(VK_CONTROL, 0, KEYEVENTF_KEYUP);
        } else if (ok) ok = type(wide, units);
    }
    if (ok && pasting) {
        Sleep(PASTE_MS);
        if (back || since_len) {
            int64_t more = lungo_typed_meanwhile(since, cap, &since_len);
            for (int64_t i = 0; i < more; i++) press(VK_BACK, 0);
            if (more < 0) go = ok = false;
        }
    }
    if (ok) {
        for (uint32_t i = 0; i < back && ok; i++) ok = press(VK_LEFT, KEYEVENTF_EXTENDEDKEY);
        int since_units;
        wchar_t *again = to_wide(since, since_len, &since_units);
        if (again && ok) type(again, since_units);
        free(again);
    }
    if (pasting) return_clipboard();
    free(wide);
    if (go && !ok) return NOT_TAKEN; // Windows refuses input for programs that run as administrator
    return go ? (int32_t)since_len : 0;
}

int32_t lungo_app(uint8_t *name, size_t cap) {
    DWORD id = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &id);
    HANDLE process = id ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id) : NULL;
    if (!process) return 0;
    wchar_t path[1024];
    DWORD units = ARRAYSIZE(path);
    BOOL found = QueryFullProcessImageNameW(process, 0, path, &units);
    CloseHandle(process);
    if (!found) return 0;
    const wchar_t *file = wcsrchr(path, L'\\');
    file = file ? file + 1 : path;
    return WideCharToMultiByte(CP_UTF8, 0, file, (int)wcslen(file), (char *)name, (int)cap, NULL, NULL);
}

int64_t lungo_clipboard(uint8_t *text, size_t cap) {
    if (!open_clipboard()) return 0;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *from = data ? GlobalLock(data) : NULL;
    int len = 0;
    if (from) {
        int units = (int)wcsnlen(from, GlobalSize(data) / sizeof *from);
        while (units > 0 && WideCharToMultiByte(CP_UTF8, 0, from, units, NULL, 0, NULL, NULL) > (int)cap) units = units * 3 / 4;
        if (units > 0 && IS_HIGH_SURROGATE(from[units - 1])) units--;
        if (units > 0) len = WideCharToMultiByte(CP_UTF8, 0, from, units, (char *)text, (int)cap, NULL, NULL);
        GlobalUnlock(data);
    }
    CloseClipboard();
    return len;
}
