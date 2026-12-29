// Presses keys, and checks what arrives in a text view of its own. Usage: macos-app PROGRAM
// Expects a US keyboard layout, and the Accessibility permission for the program that starts it.
#import <Cocoa/Cocoa.h>

static NSTextView *view;

static void run_for(double seconds) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (end.timeIntervalSinceNow > 0) {
        NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:end inMode:NSDefaultRunLoopMode dequeue:YES];
        if (event) [NSApp sendEvent:event];
    }
}

static void move_key(CGKeyCode key, bool down, CGEventFlags flags) {
    static CGEventSourceRef keyboard;
    if (!keyboard) keyboard = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    CGEventRef event = CGEventCreateKeyboardEvent(keyboard, key, down);
    CGEventSetFlags(event, flags);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    run_for(0.015);
}

static void press(CGKeyCode key, CGEventFlags flags) {
    // macOS takes the character of an event from the keys that are down, so press Shift like a person.
    if (flags & kCGEventFlagMaskShift) move_key(56, true, kCGEventFlagMaskShift);
    move_key(key, true, flags);
    move_key(key, false, flags);
    if (flags & kCGEventFlagMaskShift) move_key(56, false, 0);
}

static void type(NSString *text) {
    static const char plain[] = "asdfhgzxcv\0bqweryt123465=97-80]ou[ip\0lj'k;\\,/nm.\0 ", shifted[] = "ASDFHGZXCV\0BQWERYT!@#$^%+(&_*)}OU{IP\0LJ\"K:|<?NM>\0 ";
    for (NSUInteger i = 0; i < text.length; i++) {
        char c = (char)[text characterAtIndex:i];
        for (CGKeyCode key = 0; key < sizeof plain - 1; key++) {
            if (plain[key] == c) press(key, 0);
            else if (shifted[key] == c) press(key, kCGEventFlagMaskShift);
            else continue;
            break;
        }
    }
}

static void expect(NSString *typed, NSString *wanted) {
    press(115, kCGEventFlagMaskSecondaryFn); // Home, so that Lungo forgets the last test
    view.string = @"";
    type(typed);
    run_for(1.5);
    if (![view.string isEqual:wanted]) {
        printf("FAIL: typed '%s', got '%s', wanted '%s'\n", typed.UTF8String, view.string.UTF8String, wanted.UTF8String);
        exit(1);
    }
    printf("  ok: %s -> %s\n", typed.UTF8String, wanted.UTF8String);
}

static void run(NSString *program, NSString *command) {
    NSTask *task = [NSTask launchedTaskWithExecutableURL:[NSURL fileURLWithPath:program] arguments:@[command] error:NULL terminationHandler:nil];
    while (task.running) run_for(0.05);
    if (task.terminationStatus != 0) exit(1);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
        setvbuf(stdout, NULL, _IONBF, 0);
        NSString *program = @(argv[1]);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSMenu *bar = [NSMenu new], *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
        [bar addItemWithTitle:@"Test" action:nil keyEquivalent:@""].submenu = [NSMenu new];
        [bar addItemWithTitle:@"Edit" action:nil keyEquivalent:@""].submenu = edit;
        [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
        NSApp.mainMenu = bar;
        [NSApp finishLaunching];
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, 500, 300) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        view = [[NSTextView alloc] initWithFrame:window.contentView.bounds];
        view.automaticSpellingCorrectionEnabled = view.automaticTextReplacementEnabled = view.automaticQuoteSubstitutionEnabled = NO;
        [window.contentView addSubview:view];
        [window makeKeyAndOrderFront:nil];
        [window makeFirstResponder:view];
        [NSApp activateIgnoringOtherApps:YES];
        run_for(2);
        if (!NSApp.active) return printf("FAIL: the test window is not in front\n"), 1;

        printf("permissions: accessibility %d, input monitoring %d, post %d\n", AXIsProcessTrusted(), CGPreflightListenEventAccess(), CGPreflightPostEventAccess());
        run(program, @"on");
        run_for(0.5);
        NSPasteboard *board = NSPasteboard.generalPasteboard;
        [board clearContents];
        [board setString:@"keep me" forType:NSPasteboardTypeString];
        expect(@"k:aese", @"käse");
        expect(@"Teh cat, ateh teh.", @"The cat, ateh the.");
        expect(@"hi :face!", @"hi 😀!");
        expect(@":bx", @"<b>x</b>");
        expect(@"a:linesb", @"aone\ntwob");
        if (![[board stringForType:NSPasteboardTypeString] isEqual:@"keep me"]) return printf("FAIL: the clipboard did not come back\n"), 1;
        expect(@":run now", @"[done] now");
        run(program, @"off");
        expect(@":ae", @":ae");
        printf("ok: macOS\n");
    }
    return 0;
}
