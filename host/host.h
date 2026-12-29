// What Lungo needs from the operating system. Each system implements it in one file.
// Only the session process calls this, from its main thread. Text is UTF-8 and not NUL-terminated.
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum { LISTENING, NO_PERMISSION, NO_DESKTOP, NO_DEVICES, NOT_POSSIBLE } Started;
// What `lungo_wait` returns instead of the length of the typed text.
typedef enum { TIME_PASSED = 0, BACKSPACE = -1, MOVED = -2, TURN_OFF = -3, EDIT = -4 } Event;
// The app does not take text, such as a password field, or Linux has no program for the clipboard.
typedef enum { NOT_TAKEN = -1, NO_CLIPBOARD = -2 } Refused;

// Starts to listen to the keyboard, and shows the icon. Returns a Started.
// `ask` lets the system ask the user for permission.
int32_t lungo_start(int32_t ask);

// Waits up to `ms` for the first event. Copies typed text into `text` and returns its length, or returns
// an Event. Never reports what `lungo_insert` typed.
int32_t lungo_wait(uint32_t ms, uint8_t *text, size_t cap);

// Deletes `erase` characters before the cursor, inserts `text`, and moves the cursor `back` characters to the left.
// `paste` asks to use the clipboard, whose contents come back afterwards.
// `since` holds `since_len` bytes that the user typed after those `erase` characters. lungo_insert adds what they
// type until it starts, deletes that too, and types it again at the end. Returns the new length of `since`.
// Returns 0 and changes nothing if the user did something else in the meantime.
// Returns NOT_TAKEN or NO_CLIPBOARD, and changes nothing, if it cannot insert.
int32_t lungo_insert(uint32_t erase, const uint8_t *text, size_t len, uint32_t back, int32_t paste, uint8_t *since, size_t cap, size_t since_len);

// Copies names of the app in front into `name` and returns their length, or 0 when the system does not tell.
int32_t lungo_app(uint8_t *name, size_t cap);

// Copies the text on the clipboard into `text` and returns its length.
int64_t lungo_clipboard(uint8_t *text, size_t cap);

// Shows `text` at the icon. `warn` marks the icon.
void lungo_status(const uint8_t *text, size_t len, int32_t warn);

// Adds to `since` what the user typed by now. False if they did something else.
static inline bool lungo_catch_up(uint8_t *since, size_t cap, size_t *len) {
    while (cap - *len >= 64) { // room for what one key can type
        int32_t what = lungo_wait(0, since + *len, cap - *len);
        if (what == TIME_PASSED) return true;
        if (what == BACKSPACE && *len > 0) {
            while (--*len > 0 && (since[*len] & 0xc0) == 0x80) {}
        } else if (what < 0) return false;
        else *len += (size_t)what;
    }
    return false;
}

// How many characters are in `len` bytes of UTF-8.
static inline uint32_t lungo_count(const uint8_t *text, size_t len) {
    uint32_t count = 0;
    for (size_t i = 0; i < len; i++) count += (text[i] & 0xc0) != 0x80;
    return count;
}

// After a paste: finds out how many characters the user typed while the app was busy with it. They are behind the
// text now, but belong behind `since`, so they are added there. Returns -1 if the user did something else.
static inline int64_t lungo_typed_meanwhile(uint8_t *since, size_t cap, size_t *len) {
    size_t had = *len;
    if (!lungo_catch_up(since, cap, len) || *len < had) return -1;
    return lungo_count(since + had, *len - had);
}

#ifdef _WIN32
// Starts this program with the argument "session", outside the job object that ends with the command.
int32_t lungo_start_session(void);
#endif
