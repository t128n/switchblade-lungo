// X11 lets any program watch and send keys. Wayland does not, so there Lungo reads the keyboard devices
// and types on a virtual keyboard. Both name keys by X keycode, which is the kernel's code plus 8.
#define _GNU_SOURCE
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XInput2.h>
#include <X11/extensions/XTest.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

#include "host.h"

#define OWN_KEYBOARD "Lungo virtual keyboard"
#define KEYCODE(code) ((code) + 8)
#define SHORTCUT_MODS (ControlMask | Mod1Mask | Mod4Mask)
#define TYPING_MODS (ShiftMask | Mod5Mask) // Mod5 is AltGr
#define MAX_DEVICES 64
#define PASTE_MS 300 // an app reads the clipboard when it gets to the key
#define BITS(n) (((n) + 8 * sizeof(long)) / (8 * sizeof(long)))

extern char **environ;

static Display *x; // NULL on Wayland
static int xi_opcode, xkb_event;
static Atom active_window;

static struct {
    struct wl_display *display;
    struct wl_seat *seat;
    struct wl_keyboard *keyboard;
    struct xkb_context *context;
    struct xkb_keymap *keymap;
    struct xkb_state *state;
    int uinput, folder; // folder: tells about new devices
    // Asking which keys are down empties the queue of a file, so `keys` is a second one for that.
    struct { int fd, keys, number; bool keyboard; } devices[MAX_DEVICES];
    int device_count;
} way = {.uinput = -1, .folder = -1};

static int64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void pause_ms(int ms) { nanosleep(&(struct timespec){ms / 1000, ms % 1000 * 1000000L}, NULL); }

// ---- Programs: the clipboard and notifications

// Runs a program. Sends `in` to it, or collects up to `cap` bytes of what it prints. Returns their number, or -1 if it fails.
static int64_t run(const char *const argv[], const uint8_t *in, size_t in_len, uint8_t *out, size_t cap) {
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) < 0) return -1;
    int child_end = out ? ends[1] : ends[0], own_end = out ? ends[0] : ends[1];
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    // wl-copy and xclip stay behind to serve the clipboard, so do not let them hold a pipe open.
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_adddup2(&files, child_end, out ? 1 : 0);
    pid_t child;
    int failed = posix_spawnp(&child, argv[0], &files, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&files);
    close(child_end);
    if (failed) {
        close(own_end);
        return -1;
    }
    int64_t total = 0;
    if (out) {
        int64_t end = now_ms() + 2000; // the program that owns the clipboard may hang
        for (;;) {
            struct pollfd on = {.fd = own_end, .events = POLLIN};
            int64_t left = end - now_ms();
            if (left <= 0 || poll(&on, 1, (int)left) <= 0) {
                kill(child, SIGKILL);
                break;
            }
            uint8_t rest[4096];
            bool full = (size_t)total == cap;
            ssize_t n = read(own_end, full ? rest : out + total, full ? sizeof rest : cap - (size_t)total);
            if (n <= 0) break;
            if (!full) total += n;
        }
    } else {
        for (size_t at = 0; at < in_len;) {
            ssize_t n = write(own_end, in + at, in_len - at);
            if (n <= 0) break;
            at += (size_t)n;
        }
    }
    close(own_end);
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? total : -1;
}

static int64_t read_selection(bool primary, uint8_t *text, size_t cap) {
    const char *const wayland[] = {"wl-paste", "--no-newline", "--type", "text", primary ? "--primary" : NULL, NULL};
    const char *const x11[] = {"xclip", "-selection", primary ? "primary" : "clipboard", "-out", "-target", "UTF8_STRING", NULL};
    return run(getenv("WAYLAND_DISPLAY") ? wayland : x11, NULL, 0, text, cap);
}

static bool write_selection(bool primary, const uint8_t *text, size_t len) {
    const char *const wayland[] = {"wl-copy", "--type", "text/plain;charset=utf-8", primary ? "--primary" : NULL, NULL};
    const char *const x11[] = {"xclip", "-selection", primary ? "primary" : "clipboard", "-in", NULL};
    return run(getenv("WAYLAND_DISPLAY") ? wayland : x11, text, len, NULL, 0) >= 0;
}

int64_t lungo_clipboard(uint8_t *text, size_t cap) {
    int64_t len = read_selection(false, text, cap);
    return len < 0 ? 0 : len;
}

void lungo_status(const uint8_t *text, size_t len, int32_t warn) {
    static bool told;
    if (told && !warn) return; // Linux has no icon that every desktop shows, so only tell the news
    told = true;
    char body[512];
    snprintf(body, sizeof body, "%.*s", (int)len, text);
    const char *const argv[] = {"notify-send", "--app-name=Lungo", warn ? "--icon=dialog-warning" : "--icon=input-keyboard",
                                "--hint=string:x-canonical-private-synchronous:switchblade-lungo",
                                warn ? "Problem in your text expansions" : "Text expansion is on", body, NULL};
    run(argv, (const uint8_t *)"", 0, NULL, 0);
}

// ---- Keys

// `mods` count for a key press now. `locked` are only locked, such as Caps Lock. `held` are down.
typedef struct { unsigned mods, locked, held, group; } Keyboard;
static Keyboard now;
static Keyboard then; // X11: at the event that next_x11 reads, which may have waited for a while

static void look_at_keyboard(void) {
    if (x) {
        XkbStateRec state;
        XkbGetState(x, XkbUseCoreKbd, &state);
        now.mods = state.mods, now.locked = state.locked_mods, now.held = state.base_mods, now.group = state.group;
        return;
    }
    now.mods = xkb_state_serialize_mods(way.state, XKB_STATE_MODS_EFFECTIVE);
    now.locked = xkb_state_serialize_mods(way.state, XKB_STATE_MODS_LOCKED);
}

static xkb_keysym_t symbol(unsigned keycode, unsigned mods, unsigned group) {
    if (x) {
        unsigned used;
        KeySym found = NoSymbol;
        XkbLookupKeySym(x, (KeyCode)keycode, XkbBuildCoreState(mods, group), &used, &found);
        return (xkb_keysym_t)found;
    }
    struct xkb_state *state = xkb_state_new(way.keymap);
    xkb_state_update_mask(state, mods, 0, 0, 0, 0, 0);
    xkb_keysym_t found = xkb_state_key_get_one_sym(state, keycode);
    xkb_state_unref(state);
    return found;
}

static size_t put_utf8(uint32_t c, uint8_t *out) {
    if (c < 0x80) return out[0] = (uint8_t)c, 1;
    if (c < 0x800) return out[0] = (uint8_t)(0xc0 | c >> 6), out[1] = (uint8_t)(0x80 | (c & 63)), 2;
    if (c < 0x10000)
        return out[0] = (uint8_t)(0xe0 | c >> 12), out[1] = (uint8_t)(0x80 | (c >> 6 & 63)), out[2] = (uint8_t)(0x80 | (c & 63)), 3;
    return out[0] = (uint8_t)(0xf0 | c >> 18), out[1] = (uint8_t)(0x80 | (c >> 12 & 63)), out[2] = (uint8_t)(0x80 | (c >> 6 & 63)),
           out[3] = (uint8_t)(0x80 | (c & 63)), 4;
}

// The text or Event for a key press, or TIME_PASSED when it does not matter.
static int32_t pressed(xkb_keysym_t key, unsigned mods, uint8_t *text, size_t cap) {
    bool modifier = (key >= XKB_KEY_Shift_L && key <= XKB_KEY_Hyper_R) || (key >= XKB_KEY_ISO_Lock && key <= XKB_KEY_ISO_Level5_Lock) ||
                    key == XKB_KEY_Num_Lock || key == XKB_KEY_Mode_switch;
    bool dead = key >= XKB_KEY_dead_grave && key < XKB_KEY_ch; // newer dead keys have no name yet in older libraries
    if (modifier || dead || key == XKB_KEY_Multi_key || key == XKB_KEY_NoSymbol) return TIME_PASSED;
    if (mods & SHORTCUT_MODS) return MOVED;
    if (key == XKB_KEY_BackSpace) return BACKSPACE;
    uint32_t c = xkb_keysym_to_utf32(key);
    if (c < 0x20 || c == 0x7f || cap < 4) return MOVED;
    return (int32_t)put_utf8(c, text);
}

// X11 also reports the keys that this program presses. These are the ones that it has not reported yet.
static uint8_t own_keys[1 << 16];
static uint16_t own_first, own_end;

static void send_key(unsigned keycode, bool down) {
    if (x) {
        if (down) own_keys[own_end++] = (uint8_t)keycode;
        XTestFakeKeyEvent(x, keycode, down, CurrentTime); // all go out together, so keys of the user hardly get between
    } else {
        struct input_event events[] = {{.type = EV_KEY, .code = (uint16_t)(keycode - 8), .value = down}, {.type = EV_SYN, .code = SYN_REPORT}};
        if (write(way.uinput, events, sizeof events) == sizeof events) pause_ms(1); // the compositor's queue is short
    }
}

static char down[32]; // the keys that the user held down on X11 when this program started to type

static void press(unsigned keycode, unsigned mods) {
    if (x && down[keycode / 8] >> keycode % 8 & 1) { // X11 ignores a second press
        send_key(keycode, false);
        down[keycode / 8] &= (char)~(1 << keycode % 8);
    }
    if (mods & ShiftMask) send_key(KEYCODE(KEY_LEFTSHIFT), true);
    if (mods & Mod5Mask) send_key(KEYCODE(KEY_RIGHTALT), true);
    send_key(keycode, true);
    send_key(keycode, false);
    if (mods & Mod5Mask) send_key(KEYCODE(KEY_RIGHTALT), false);
    if (mods & ShiftMask) send_key(KEYCODE(KEY_LEFTSHIFT), false);
}

typedef struct { uint8_t keycode, mods; } Stroke;

// The key that types `c` on the user's layout, after look_at_keyboard. The keycode is 0 when there is none.
static Stroke stroke_for(uint32_t c) {
    static struct { uint32_t c; unsigned locked; Stroke stroke; } known[64];
    if (c == '\n') return (Stroke){KEYCODE(KEY_ENTER), 0};
    if (c == '\t') return (Stroke){KEYCODE(KEY_TAB), 0};
    unsigned locked = now.locked;
    // The layout can change between two texts, so check what was found before.
    typeof(known[0]) *slot = &known[c % 64];
    if (slot->c == c && slot->locked == locked && slot->stroke.keycode &&
        xkb_keysym_to_utf32(symbol(slot->stroke.keycode, slot->stroke.mods | locked, now.group)) == c)
        return slot->stroke;
    static const uint8_t levels[] = {0, ShiftMask, Mod5Mask, ShiftMask | Mod5Mask};
    for (size_t level = 0; level < 4; level++) {
        for (unsigned keycode = 9; keycode < KEYCODE(KEY_KP7); keycode++) { // leave out the number pad
            if (xkb_keysym_to_utf32(symbol(keycode, levels[level] | locked, now.group)) != c) continue;
            slot->c = c, slot->locked = locked, slot->stroke = (Stroke){(uint8_t)keycode, levels[level]};
            return slot->stroke;
        }
    }
    return (Stroke){0};
}

// ---- X11

static int ignore_error(Display *display, XErrorEvent *error) {
    (void)display, (void)error; // for example, the window in front has just closed
    return 0;
}

static int32_t start_x11(void) {
    x = XOpenDisplay(NULL);
    if (!x) return NO_DESKTOP;
    XSetErrorHandler(ignore_error);
    int event, error, major = 2, minor = 0;
    if (!XQueryExtension(x, "XInputExtension", &xi_opcode, &event, &error) || XIQueryVersion(x, &major, &minor) != Success ||
        !XTestQueryExtension(x, &event, &error, &major, &minor))
        return NOT_POSSIBLE;
    uint8_t bits[XIMaskLen(XI_LASTEVENT)] = {0};
    XISetMask(bits, XI_RawKeyPress);
    XISetMask(bits, XI_RawButtonPress);
    XISelectEvents(x, DefaultRootWindow(x), &(XIEventMask){XIAllMasterDevices, sizeof bits, bits}, 1);
    active_window = XInternAtom(x, "_NET_ACTIVE_WINDOW", False);
    XSelectInput(x, DefaultRootWindow(x), PropertyChangeMask);
    int xkb_major = XkbMajorVersion, xkb_minor = XkbMinorVersion, opcode;
    if (!XkbQueryExtension(x, &opcode, &xkb_event, &error, &xkb_major, &xkb_minor)) return NOT_POSSIBLE;
    XkbSelectEventDetails(x, XkbUseCoreKbd, XkbStateNotify, XkbAllStateComponentsMask, XkbAllStateComponentsMask);
    look_at_keyboard();
    then = now;
    XSync(x, False);
    return LISTENING;
}

static int32_t next_x11(uint8_t *text, size_t cap) {
    while (XPending(x)) {
        XEvent event;
        XNextEvent(x, &event);
        if (event.type == MappingNotify) XRefreshKeyboardMapping(&event.xmapping);
        if (event.type == xkb_event && ((XkbEvent *)&event)->any.xkb_type == XkbStateNotify) {
            const XkbStateNotifyEvent *state = &((XkbEvent *)&event)->state;
            then = (Keyboard){state->mods, state->locked_mods, state->base_mods, (unsigned)state->group};
            continue;
        }
        if (event.type == PropertyNotify && event.xproperty.atom == active_window) return MOVED;
        if (event.xcookie.type != GenericEvent || event.xcookie.extension != xi_opcode || !XGetEventData(x, &event.xcookie)) continue;
        int32_t what = MOVED;
        XIRawEvent *raw = event.xcookie.data;
        if (event.xcookie.evtype == XI_RawKeyPress && own_first != own_end && own_keys[own_first] == raw->detail) {
            own_first++;
            what = TIME_PASSED;
        } else if (event.xcookie.evtype == XI_RawKeyPress) {
            what = pressed(symbol((unsigned)raw->detail, then.mods, then.group), then.mods, text, cap);
        }
        XFreeEventData(x, &event.xcookie);
        if (what != TIME_PASSED) return what;
    }
    own_first = own_end; // lungo_insert waits until all of them are in the queue
    return TIME_PASSED;
}

int32_t lungo_app(uint8_t *name, size_t cap) {
    if (!x) return 0; // Wayland does not tell
    Atom type;
    int format, len = 0;
    unsigned long count, rest;
    unsigned char *data = NULL;
    XClassHint hint = {0};
    if (XGetWindowProperty(x, DefaultRootWindow(x), active_window, 0, 1, False, AnyPropertyType, &type, &format, &count, &rest, &data) == Success &&
        data && count == 1 && XGetClassHint(x, *(Window *)data, &hint)) {
        len = snprintf((char *)name, cap, "%s %s", hint.res_name ? hint.res_name : "", hint.res_class ? hint.res_class : "");
        XFree(hint.res_name);
        XFree(hint.res_class);
    }
    if (data) XFree(data);
    return len < (int)cap ? len : (int)cap - 1;
}

// ---- Wayland

static void use_keymap(struct xkb_keymap *keymap) {
    if (!keymap) return;
    xkb_state_unref(way.state);
    xkb_keymap_unref(way.keymap);
    way.keymap = keymap;
    way.state = xkb_state_new(keymap);
}

static void on_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int fd, uint32_t size) {
    (void)data, (void)keyboard;
    char *map = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (map == MAP_FAILED) return;
    use_keymap(xkb_keymap_new_from_buffer(way.context, map, strnlen(map, size), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS));
    munmap(map, size);
}

static void on_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *f, struct wl_array *a) { (void)d, (void)k, (void)s, (void)f, (void)a; }
static void on_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *f) { (void)d, (void)k, (void)s, (void)f; }
static void on_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t c, uint32_t v) { (void)d, (void)k, (void)s, (void)t, (void)c, (void)v; }
static void on_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d, (void)k, (void)s, (void)a, (void)b, (void)c, (void)g; }
static void on_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t w) { (void)d, (void)k, (void)r, (void)w; }
static const struct wl_keyboard_listener keyboard_listener = {on_keymap, on_enter, on_leave, on_key, on_mods, on_repeat};

static void on_capabilities(void *data, struct wl_seat *seat, uint32_t has) {
    (void)data;
    if (!(has & WL_SEAT_CAPABILITY_KEYBOARD) || way.keyboard) return;
    way.keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(way.keyboard, &keyboard_listener, NULL);
}

static void on_seat_name(void *data, struct wl_seat *seat, const char *name) { (void)data, (void)seat, (void)name; }
static const struct wl_seat_listener seat_listener = {on_capabilities, on_seat_name};

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    (void)data;
    if (way.seat || strcmp(interface, "wl_seat") != 0) return;
    way.seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 4 ? version : 4);
    wl_seat_add_listener(way.seat, &seat_listener, NULL);
}

static void on_global_gone(void *data, struct wl_registry *registry, uint32_t name) { (void)data, (void)registry, (void)name; }
static const struct wl_registry_listener registry_listener = {on_global, on_global_gone};

static bool has_bit(const unsigned long *bits, unsigned n) { return bits[n / (8 * sizeof(long))] >> n % (8 * sizeof(long)) & 1; }

// Opens keyboards and mice that are not open yet.
static void find_devices(void) {
    DIR *folder = opendir("/dev/input");
    if (!folder) return;
    for (struct dirent *entry; (entry = readdir(folder)) && way.device_count < MAX_DEVICES;) {
        int number;
        if (sscanf(entry->d_name, "event%d", &number) != 1) continue;
        bool open_already = false;
        for (int i = 0; i < way.device_count; i++) open_already |= way.devices[i].number == number;
        if (open_already) continue;
        int fd = openat(dirfd(folder), entry->d_name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned long keys[BITS(KEY_MAX)] = {0};
        char name[256] = "";
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
        ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
        bool keyboard = has_bit(keys, KEY_A) && has_bit(keys, KEY_Z);
        bool useful = keyboard || has_bit(keys, BTN_LEFT) || has_bit(keys, BTN_TOUCH);
        if (!useful || strcmp(name, OWN_KEYBOARD) == 0) {
            close(fd);
            continue;
        }
        way.devices[way.device_count].fd = fd;
        way.devices[way.device_count].keyboard = keyboard;
        way.devices[way.device_count].keys = openat(dirfd(folder), entry->d_name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        way.devices[way.device_count++].number = number;
    }
    closedir(folder);
}

static int32_t start_wayland(void) {
    way.display = wl_display_connect(NULL);
    way.context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!way.display || !way.context) return NO_DESKTOP;
    struct wl_registry *registry = wl_display_get_registry(way.display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    for (int i = 0; i < 3; i++) wl_display_roundtrip(way.display); // the seat, its keyboard, its keymap
    if (!way.keymap) use_keymap(xkb_keymap_new_from_names(way.context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS));
    if (!way.keymap) return NOT_POSSIBLE;

    way.uinput = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    if (way.uinput < 0) return NO_DEVICES;
    ioctl(way.uinput, UI_SET_EVBIT, EV_KEY);
    for (int key = KEY_ESC; key < KEY_MICMUTE; key++) ioctl(way.uinput, UI_SET_KEYBIT, key);
    struct uinput_setup setup = {.id = {.bustype = BUS_VIRTUAL, .vendor = 1, .product = 1}, .name = OWN_KEYBOARD};
    if (ioctl(way.uinput, UI_DEV_SETUP, &setup) < 0 || ioctl(way.uinput, UI_DEV_CREATE) < 0) return NOT_POSSIBLE;

    way.folder = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    inotify_add_watch(way.folder, "/dev/input", IN_CREATE | IN_ATTRIB); // access comes a moment after the device
    find_devices();
    if (way.device_count == 0) return NO_DEVICES;
    unsigned long lights[BITS(LED_MAX)] = {0};
    for (int i = 0; i < way.device_count; i++) ioctl(way.devices[i].fd, EVIOCGLED(sizeof lights), lights);
    if (has_bit(lights, LED_CAPSL)) xkb_state_update_mask(way.state, 0, 0, LockMask, 0, 0, 0);
    return LISTENING;
}

static int32_t next_wayland(uint8_t *text, size_t cap) {
    for (int i = 0; i < way.device_count; i++) {
        struct input_event event;
        ssize_t n;
        while ((n = read(way.devices[i].fd, &event, sizeof event)) == sizeof event) {
            if (event.type == EV_SYN && event.code == SYN_DROPPED) return MOVED;
            if (event.type != EV_KEY) continue;
            if (event.code >= BTN_MISC && event.code < KEY_OK) { // buttons and touches
                if (event.value == 1 && (event.code == BTN_TOUCH || event.code < BTN_JOYSTICK)) return MOVED;
                continue;
            }
            unsigned keycode = KEYCODE(event.code);
            int32_t what = TIME_PASSED;
            look_at_keyboard();
            if (event.value != 0) what = pressed(xkb_state_key_get_one_sym(way.state, keycode), now.mods, text, cap);
            if (event.value != 2) xkb_state_update_key(way.state, keycode, event.value ? XKB_KEY_DOWN : XKB_KEY_UP);
            if (what != TIME_PASSED) return what;
        }
        if (n < 0 && errno == ENODEV) { // unplugged
            close(way.devices[i].fd);
            close(way.devices[i].keys);
            way.devices[i--] = way.devices[--way.device_count];
        }
    }
    return TIME_PASSED;
}

// ---- What host.h promises

int32_t lungo_start(int32_t ask) {
    (void)ask;
    signal(SIGPIPE, SIG_IGN);
    if (getenv("WAYLAND_DISPLAY")) return start_wayland();
    return getenv("DISPLAY") ? start_x11() : NO_DESKTOP;
}

int32_t lungo_wait(uint32_t ms, uint8_t *text, size_t cap) {
    int64_t end = now_ms() + ms;
    for (;;) {
        int32_t what = x ? next_x11(text, cap) : next_wayland(text, cap);
        if (what != TIME_PASSED) return what;
        int64_t left = end - now_ms();
        if (left <= 0) return TIME_PASSED;

        struct pollfd on[MAX_DEVICES + 2];
        nfds_t count = 0;
        if (x) on[count++] = (struct pollfd){.fd = ConnectionNumber(x), .events = POLLIN};
        else {
            wl_display_dispatch_pending(way.display);
            wl_display_flush(way.display);
            on[count++] = (struct pollfd){.fd = wl_display_get_fd(way.display), .events = POLLIN};
            on[count++] = (struct pollfd){.fd = way.folder, .events = POLLIN};
            for (int i = 0; i < way.device_count; i++) on[count++] = (struct pollfd){.fd = way.devices[i].fd, .events = POLLIN};
        }
        if (poll(on, count, (int)left) <= 0 || x) continue;
        if (on[0].revents && wl_display_dispatch(way.display) < 0) return TURN_OFF; // the user logged out
        if (on[1].revents) {
            char news[4096];
            while (read(way.folder, news, sizeof news) > 0) {}
            find_devices();
        }
    }
}

// On Wayland, this program can keep what the user types from the desktop for a moment. The kernel ends that
// when the program ends.
static bool holding;

static void hold_keyboards(bool hold) {
    for (int i = 0; i < way.device_count; i++) {
        if (way.devices[i].keyboard) ioctl(way.devices[i].fd, EVIOCGRAB, (void *)(intptr_t)hold);
    }
    holding = hold;
}

// Tells whether a key is down, and whether a modifier key is.
static void see_keys(bool *any, bool *modifier) {
    static const int modifiers[] = {KEY_LEFTSHIFT, KEY_RIGHTSHIFT, KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTALT, KEY_RIGHTALT, KEY_LEFTMETA, KEY_RIGHTMETA};
    *any = *modifier = false;
    for (int i = 0; i < way.device_count; i++) {
        unsigned long keys[BITS(KEY_MAX)] = {0};
        ioctl(way.devices[i].keys, EVIOCGKEY(sizeof keys), keys);
        for (unsigned key = KEY_ESC; key < BTN_MISC; key++) *any |= has_bit(keys, key);
        for (size_t m = 0; m < sizeof modifiers / sizeof *modifiers; m++) *modifier |= has_bit(keys, (unsigned)modifiers[m]);
    }
}

// Waits a moment until no modifier key is down, because it would change what this program types.
// On Wayland, it waits for the other keys too, and then holds the keyboards. The desktop would ignore a second press of
// a key, and would never learn that the user let go of it.
static bool hands_off(void) {
    bool any, modifier = true;
    for (int tries = 0; tries < 200; tries++) {
        if (x) {
            look_at_keyboard();
            modifier = now.held & (SHORTCUT_MODS | TYPING_MODS);
            XQueryKeymap(x, down);
            if (!modifier) return true;
        } else {
            see_keys(&any, &modifier);
            if (!any) {
                hold_keyboards(true);
                see_keys(&any, &modifier); // the user may have been faster
                if (!any) return true;
                hold_keyboards(false);
            }
        }
        pause_ms(5);
    }
    return !modifier;
}

static uint8_t before[2][1 << 20]; // the clipboard and the primary selection
static int64_t before_len[2];

// Puts `text` on the clipboard. False, and nothing changed, when that is not possible or would lose something.
static bool lend_clipboard(const uint8_t *text, size_t len, bool can_type) {
    for (int primary = 0; primary < 2; primary++) before_len[primary] = read_selection(primary, before[primary], sizeof before[0]);
    // The clipboard may hold a picture, which would get lost.
    if (before_len[0] < 0 && can_type) return false;
    if (!write_selection(false, text, len)) return false;
    // Shift+Insert works in terminals too, where Ctrl+V does not. Some of them take the primary selection.
    write_selection(true, text, len);
    pause_ms(50);
    return true;
}

static void return_clipboard(void) {
    for (int primary = 0; primary < 2; primary++) write_selection(primary, before[primary], before_len[primary] < 0 ? 0 : (size_t)before_len[primary]);
}

// Decodes the character at `at`, and moves `at` behind it. The text is valid UTF-8.
static uint32_t next_char(const uint8_t *text, size_t len, size_t *at) {
    uint8_t lead = text[(*at)++];
    int more = lead < 0xc0 ? 0 : lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
    uint32_t c = more ? lead & (0x3fu >> more) : lead;
    for (; more > 0 && *at < len; more--) c = c << 6 | (text[(*at)++] & 63);
    return c;
}

static void type(const uint8_t *text, size_t len) {
    for (size_t at = 0; at < len;) {
        Stroke stroke = stroke_for(next_char(text, len, &at));
        if (stroke.keycode) press(stroke.keycode, stroke.mods);
    }
}

int32_t lungo_insert(uint32_t erase, const uint8_t *text, size_t len, uint32_t back, int32_t paste, uint8_t *since, size_t cap, size_t since_len) {
    look_at_keyboard();
    bool can_type = true;
    for (size_t at = 0; at < len && can_type;) can_type = stroke_for(next_char(text, len, &at)).keycode != 0;
    bool pasting = (paste || !can_type) && lend_clipboard(text, len, can_type);
    if (!pasting && !can_type) return NO_CLIPBOARD;

    bool go = hands_off() && lungo_catch_up(since, cap, &since_len);
    if (go) {
        erase += lungo_count(since, since_len);
        for (uint32_t i = 0; i < erase; i++) press(KEYCODE(KEY_BACKSPACE), 0);
        if (pasting) press(KEYCODE(KEY_INSERT), ShiftMask);
        else type(text, len);
        if (x) XSync(x, False);
        if (holding) go = lungo_catch_up(since, cap, &since_len);
        if (pasting && holding) hold_keyboards(false);
    }
    if (go && pasting) {
        pause_ms(PASTE_MS);
        if (back || since_len) {
            int64_t more = lungo_typed_meanwhile(since, cap, &since_len);
            for (int64_t i = 0; i < more; i++) press(KEYCODE(KEY_BACKSPACE), 0);
            go = more >= 0;
        }
    }
    if (go) {
        for (uint32_t i = 0; i < back; i++) press(KEYCODE(KEY_LEFT), 0);
        size_t typed = 0;
        do {
            type(since + typed, since_len - typed);
            typed = since_len;
        } while (holding && lungo_catch_up(since, cap, &since_len) && since_len > typed);
        if (x) XSync(x, False);
    }
    if (holding) hold_keyboards(false);
    if (pasting) return_clipboard();
    return go ? (int32_t)since_len : 0;
}
