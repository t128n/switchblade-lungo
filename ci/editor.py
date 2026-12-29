"""A text editor for the tests. Knows Backspace, the left arrow key and pasting. Enter clears the text.
Usage: editor.py FILE, which always has the current text."""
import codecs
import os
import re
import sys
import tty

tty.setraw(0)
os.write(1, b"\x1b[?2004h")  # ask the terminal to mark pasted text
decode = codecs.getincrementaldecoder("utf-8")().decode
text, cursor, pasting, waiting = "", 0, False, ""
while True:
    waiting += decode(os.read(0, 4096))
    while waiting:
        key = re.match(r"\x1b(?:$|\[[0-9;]*(?:[A-Za-z~]|$))|.", waiting, re.S)[0]
        if key[0] == "\x1b" and not re.search(r"\[[0-9;]*[A-Za-z~]$", key):
            break  # the rest is still on its way
        waiting = waiting[len(key):]
        if key in ("\x1b[200~", "\x1b[201~"):
            pasting = key == "\x1b[200~"
        elif key == "\x1b[D":
            cursor = max(cursor - 1, 0)
        elif key == "\x7f":
            text, cursor = text[:max(cursor - 1, 0)] + text[cursor:], max(cursor - 1, 0)
        elif key in "\r\n" and not pasting:
            text, cursor = "", 0
        else:
            key = key.replace("\r", "\n")
            text, cursor = text[:cursor] + key + text[cursor:], cursor + len(key)
    with open(sys.argv[1], "w") as file:
        file.write(text)
    os.write(1, b"\r\x1b[2K" + ascii(text).encode())
