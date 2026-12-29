#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>

#include "host.h"

#define OWN_EVENT 0x4c554e474f // marks what this program types
#define PASTE_SECONDS 0.3      // an app reads the clipboard when it gets to the key

static NSString *string(const uint8_t *bytes, size_t len) {
    return [[NSString alloc] initWithBytes:bytes length:len encoding:NSUTF8StringEncoding] ?: @"";
}

// Copies whole characters only.
static size_t copy_text(NSString *text, uint8_t *out, size_t cap) {
    NSUInteger used = 0;
    [text getBytes:out maxLength:cap usedLength:&used encoding:NSUTF8StringEncoding options:0 range:NSMakeRange(0, text.length) remainingRange:NULL];
    return used;
}

// What happened since the last call of lungo_wait. NSString for typed text, NSNumber for an Event.
// The thread of the event tap adds to it, so lock it.
static NSMutableArray *events;
// While lungo_insert types, letters of the user only go into `events`, not to the app. The same lock protects it.
static bool holding;

// Returns `holding` as it was at this event.
static bool happened(id what) {
    bool held;
    @synchronized(events) {
        held = holding;
        if (![what isEqual:@(MOVED)] || ![events.lastObject isEqual:what]) [events addObject:what];
    }
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                    windowNumber:0 context:nil subtype:0 data1:0 data2:0]
             atStart:NO];
    return held;
}

static bool moves_cursor(CGKeyCode key) {
    switch (key) {
        case kVK_Return: case kVK_ANSI_KeypadEnter: case kVK_Tab: case kVK_Escape: case kVK_ForwardDelete: case kVK_Home: case kVK_End:
        case kVK_PageUp: case kVK_PageDown: case kVK_LeftArrow: case kVK_RightArrow: case kVK_UpArrow: case kVK_DownArrow:
            return true;
        default:
            return false;
    }
}

static CFMachPortRef tap;

// Returns true if the app must not get the event.
static bool notice(CGEventType type, CGEventRef event) {
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        happened(@(MOVED));
        CGEventTapEnable(tap, true);
        return false;
    }
    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == OWN_EVENT) return false;
    if (type != kCGEventKeyDown) { // a mouse button
        happened(@(MOVED));
        return false;
    }
    CGKeyCode key = (CGKeyCode)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
    bool shortcut = CGEventGetFlags(event) & (kCGEventFlagMaskCommand | kCGEventFlagMaskControl);
    if (key == kVK_Delete && !shortcut && !(CGEventGetFlags(event) & kCGEventFlagMaskAlternate)) {
        return happened(@(BACKSPACE));
    }
    if (shortcut || key == kVK_Delete || moves_cursor(key)) {
        happened(@(MOVED));
        return false;
    }
    UniChar typed[16];
    UniCharCount count = 0;
    CGEventKeyboardGetUnicodeString(event, 16, &count, typed);
    // Function keys have characters in a private area. A dead key has none until the next key.
    if (count == 0) return false;
    if (typed[0] < 0x20 || typed[0] == 0x7f || (typed[0] >= 0xf700 && typed[0] <= 0xf8ff)) {
        happened(@(MOVED));
        return false;
    }
    return happened([NSString stringWithCharacters:typed length:count]);
}

// macOS holds each key back until this returns.
static CGEventRef on_event(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *context) {
    (void)proxy, (void)context;
    @autoreleasepool {
        return notice(type, event) ? NULL : event;
    }
}

@interface LungoIcon : NSObject
@property NSStatusItem *item;
@end

@implementation LungoIcon
- (void)choose:(NSMenuItem *)choice {
    happened(@(choice.tag));
}

- (void)add:(NSString *)title event:(Event)what {
    NSMenuItem *choice = [self.item.menu addItemWithTitle:title action:@selector(choose:) keyEquivalent:@""];
    choice.tag = what;
    choice.target = self;
}

- (void)create {
    // macOS puts a new icon at the far left, where a full menu bar hides it. Start further right,
    // and let macOS remember where the user drags it.
    NSString *position = @"NSStatusItem Preferred Position Lungo";
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
    if (![defaults objectForKey:position]) [defaults setDouble:300 forKey:position];
    self.item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    self.item.autosaveName = @"Lungo";
    self.item.menu = [NSMenu new];
    self.item.menu.autoenablesItems = NO;
    [self.item.menu addItemWithTitle:@"" action:nil keyEquivalent:@""].enabled = NO;
    [self.item.menu addItem:NSMenuItem.separatorItem];
    [self add:@"Edit Snippets" event:EDIT];
    [self add:@"Turn Off Text Expansion" event:TURN_OFF];
}
@end

static LungoIcon *icon;

void lungo_status(const uint8_t *text, size_t len, int32_t warn) {
    @autoreleasepool {
        NSString *status = string(text, len);
        icon.item.button.image = [NSImage imageWithSystemSymbolName:warn ? @"exclamationmark.triangle" : @"text.cursor"
                                           accessibilityDescription:@"Text expansion"];
        icon.item.button.toolTip = status;
        // A long problem would make the menu as wide as the screen.
        [icon.item.menu itemAtIndex:0].title = status.length > 80 ? [[status substringToIndex:79] stringByAppendingString:@"…"] : status;
    }
}

int32_t lungo_start(int32_t ask) {
    @autoreleasepool {
        // Nil over SSH or before login, where AppKit would abort the process.
        CFDictionaryRef login = CGSessionCopyCurrentDictionary();
        if (!login) return NO_DESKTOP;
        CFRelease(login);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)@{(__bridge id)kAXTrustedCheckOptionPrompt: @(ask != 0)}))
            return NO_PERMISSION;

        events = [NSMutableArray new];
        CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventLeftMouseDown) |
                           CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventOtherMouseDown);
        // A listen-only tap gets no keys without the Input Monitoring permission. This one only needs Accessibility.
        tap = CGEventTapCreate(kCGSessionEventTap, kCGTailAppendEventTap, kCGEventTapOptionDefault, mask, on_event, NULL);
        if (!tap) return NOT_POSSIBLE;
        // On its own thread, so that a slow snippet does not hold up the keyboard.
        NSThread *thread = [[NSThread alloc] initWithBlock:^{
            CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(NULL, tap, 0);
            CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
            CFRelease(source);
            CFRunLoopRun();
        }];
        thread.qualityOfService = NSQualityOfServiceUserInteractive;
        [thread start];
        [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification
                                                                    object:nil
                                                                     queue:nil
                                                                usingBlock:^(NSNotification *note) {
                                                                    (void)note;
                                                                    happened(@(MOVED));
                                                                }];
        // App Nap would delay the first keys after a pause.
        [[maybe_unused]] static id<NSObject> awake;
        awake = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep reason:@"Text expansion"];
        icon = [LungoIcon new];
        [icon create];
        return LISTENING;
    }
}

// Handles one event. False if there was none.
static bool run_event(NSDate *until) {
    @autoreleasepool {
        NSEvent *next = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
        if (next) [NSApp sendEvent:next];
        return next != nil;
    }
}

static id next_happened(void) {
    @synchronized(events) {
        id first = events.firstObject;
        if (first) [events removeObjectAtIndex:0];
        return first;
    }
}

int32_t lungo_wait(uint32_t ms, uint8_t *text, size_t cap) {
    @autoreleasepool {
        NSDate *end = [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
        id first;
        while (!(first = next_happened())) {
            if (!run_event(end) && end.timeIntervalSinceNow <= 0) return TIME_PASSED;
        }
        if ([first isKindOfClass:NSNumber.class]) return [first intValue];
        return (int32_t)copy_text(first, text, cap);
    }
}

static void post(CGEventRef event) {
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, OWN_EVENT);
    CGEventPost(kCGSessionEventTap, event);
    CFRelease(event);
    usleep(1000); // some apps drop events that come faster
}

// Each event says which modifiers it has, so keys that the user holds down do not matter.
static void press(CGEventSourceRef source, CGKeyCode key, CGEventFlags flags) {
    for (int down = 1; down >= 0; down--) {
        CGEventRef event = CGEventCreateKeyboardEvent(source, key, down);
        CGEventSetFlags(event, flags);
        post(event);
    }
}

static void type(CGEventSourceRef source, NSString *text) {
    for (NSUInteger at = 0; at < text.length;) {
        // An event holds up to 20 units. Do not cut an emoji in two.
        NSRange part = [text rangeOfComposedCharacterSequencesForRange:NSMakeRange(at, MIN(16, text.length - at))];
        if (part.length > 20) part = [text rangeOfComposedCharacterSequenceAtIndex:at];
        part.length = MIN(part.length, 20);
        UniChar units[20];
        [text getCharacters:units range:part];
        for (int down = 1; down >= 0; down--) {
            CGEventRef event = CGEventCreateKeyboardEvent(source, 0, down);
            CGEventSetFlags(event, 0);
            CGEventKeyboardSetUnicodeString(event, part.length, units);
            post(event);
        }
        at = NSMaxRange(part);
    }
}

// The key that types "v" is elsewhere on some layouts.
static CGKeyCode key_for_v(void) {
    TISInputSourceRef input = TISCopyCurrentKeyboardLayoutInputSource();
    CFDataRef data = input ? TISGetInputSourceProperty(input, kTISPropertyUnicodeKeyLayoutData) : NULL;
    CGKeyCode found = kVK_ANSI_V;
    for (CGKeyCode key = 0; data && key < 50; key++) {
        UInt32 dead = 0;
        UniChar typed[4];
        UniCharCount count = 0;
        // Layouts such as "Dvorak - QWERTY ⌘" change while Command is down.
        UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(data), key, kUCKeyActionDown, cmdKey >> 8, LMGetKbdType(),
                       kUCKeyTranslateNoDeadKeysMask, &dead, 4, &count, typed);
        if (count == 1 && typed[0] == 'v') {
            found = key;
            break;
        }
    }
    if (input) CFRelease(input);
    return found;
}

static NSMutableArray<NSPasteboardItem *> *before; // what the user had on the clipboard

// Puts `text` on the clipboard. Returns its change count.
static NSInteger lend_clipboard(NSString *text) {
    NSPasteboard *board = NSPasteboard.generalPasteboard;
    before = [NSMutableArray new];
    for (NSPasteboardItem *item in board.pasteboardItems) {
        NSPasteboardItem *copy = [NSPasteboardItem new];
        for (NSPasteboardType kind in item.types) {
            NSData *data = [item dataForType:kind];
            if (data) [copy setData:data forType:kind];
        }
        [before addObject:copy];
    }
    NSPasteboardItem *item = [NSPasteboardItem new];
    [item setString:text forType:NSPasteboardTypeString];
    [item setString:@"" forType:@"org.nspasteboard.TransientType"]; // keeps it out of clipboard histories
    [board clearContents];
    [board writeObjects:@[item]];
    return board.changeCount;
}

static void return_clipboard(NSInteger ours) {
    NSPasteboard *board = NSPasteboard.generalPasteboard;
    if (board.changeCount == ours) { // otherwise someone copied something in the meantime
        [board clearContents];
        if (before.count) [board writeObjects:before];
    }
    before = nil;
}

// Starts or stops to hold back letters, at a moment when all earlier ones are in `since`. Returns false, and does not
// hold them, if the user did something else.
static bool hold(bool start, uint8_t *since, size_t cap, size_t *len) {
    for (;;) {
        bool go = lungo_catch_up(since, cap, len);
        @synchronized(events) {
            if (go && events.count) continue;
            holding = start && go;
            return go;
        }
    }
}

int32_t lungo_insert(uint32_t erase, const uint8_t *text, size_t len, uint32_t back, int32_t paste, uint8_t *since, size_t cap, size_t since_len) {
    @autoreleasepool {
        if (IsSecureEventInputEnabled()) return NOT_TAKEN; // a password field
        CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStatePrivate);
        if (!source) return NOT_TAKEN;
        NSString *insert = string(text, len);
        NSInteger ours = paste ? lend_clipboard(insert) : 0;
        CGKeyCode v = key_for_v();
        bool go = hold(true, since, cap, &since_len);
        if (go) {
            erase += lungo_count(since, since_len);
            for (uint32_t i = 0; i < erase; i++) press(source, kVK_Delete, 0);
            if (paste) press(source, v, kCGEventFlagMaskCommand);
            else type(source, insert);
        }
        if (go && paste) {
            go = hold(false, since, cap, &since_len);
            [NSThread sleepForTimeInterval:PASTE_SECONDS];
            if (go && (back || since_len)) {
                // What they typed during the sleep is behind the text now, but belongs behind `since`.
                size_t had = since_len;
                go = hold(true, since, cap, &since_len) && since_len >= had;
                for (uint32_t i = go ? lungo_count(since + had, since_len - had) : 0; i > 0; i--) press(source, kVK_Delete, 0);
            }
        }
        if (go) {
            for (uint32_t i = 0; i < back; i++) press(source, kVK_LeftArrow, kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn);
            size_t typed = 0;
            do {
                type(source, string(since + typed, since_len - typed));
                typed = since_len;
            } while (holding && lungo_catch_up(since, cap, &since_len) && since_len > typed);
            if (holding && hold(false, since, cap, &since_len) && since_len > typed) type(source, string(since + typed, since_len - typed));
        }
        @synchronized(events) {
            holding = false;
        }
        if (paste) return_clipboard(ours);
        CFRelease(source);
        return go ? (int32_t)since_len : 0;
    }
}

int32_t lungo_app(uint8_t *name, size_t cap) {
    @autoreleasepool {
        NSRunningApplication *front = NSWorkspace.sharedWorkspace.frontmostApplication;
        return (int32_t)copy_text([NSString stringWithFormat:@"%@ %@", front.localizedName ?: @"", front.bundleIdentifier ?: @""], name, cap);
    }
}

int64_t lungo_clipboard(uint8_t *text, size_t cap) {
    @autoreleasepool {
        return (int64_t)copy_text([NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] ?: @"", text, cap);
    }
}
