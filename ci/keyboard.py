"""A keyboard with a US layout, as the kernel sees it. Types each line of its input, a JSON string."""
import json
import sys
import time

from evdev import UInput, ecodes as e

SHIFTED = dict(zip('ABCDEFGHIJKLMNOPQRSTUVWXYZ:<>!?"', 'abcdefghijklmnopqrstuvwxyz;,.1/\''))
NAMES = {" ": "SPACE", "\n": "ENTER", ",": "COMMA", ".": "DOT", ";": "SEMICOLON", "/": "SLASH", "'": "APOSTROPHE"}

with UInput(name="Test keyboard") as keyboard:
    for line in sys.stdin:
        for c in json.loads(line):
            plain = SHIFTED.get(c, c)
            code = getattr(e, "KEY_" + NAMES.get(plain, plain.upper()))
            keys = ([e.KEY_LEFTSHIFT] if c in SHIFTED else []) + [code]
            for key, down in [(k, 1) for k in keys] + [(k, 0) for k in reversed(keys)]:
                keyboard.write(e.EV_KEY, key, down)
                keyboard.syn()
                time.sleep(0.008)
