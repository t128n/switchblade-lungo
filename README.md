# switchblade-lungo

Type a short trigger in any app and get the full text, from [Switchblade](https://github.com/anomalyco/switchblade),
on macOS, Windows and Linux. It reads the same snippet files as [Espanso](https://espanso.org).

| Command | What it does |
| --- | --- |
| **Toggle Text Expansion** | Turns it on or off. There are also separate **Turn On** and **Turn Off** commands |
| **Insert Expansion…** | Pastes one snippet, by its trigger or label. This also works while text expansion is off |
| **Edit Text Expansions** | Opens your snippets in a text editor. Changes count as soon as you save |
| **Text Expansion Status** | Shows whether it is on, and the first problem in your snippets |
| **Toggle Text Expansion at Login** | Turns it on when you log in, or stops doing so |
| **Set Up Lungo** | Opens the [install steps](#install) for the helper program |

While it is on, an icon sits in the menu bar (macOS) or in the notification area (Windows). Its menu can open your
snippets and turn text expansion off. Linux has no icon, and shows a notification.

Switchblade has its own **Snippets**, which also expand while you type on macOS and Windows. They are simpler to set up.
Lungo adds expansion on Linux, whole-word triggers, letter case, patterns, output of programs, and apps to leave alone.
If both know a trigger, both expand it, so keep each trigger in one of them.

## Install

It runs on macOS 15 or later with Apple silicon, Linux with glibc on x86-64 or ARM64, and 64-bit Windows on x86-64.

1. Install the extension:

   ```sh
   switchblade ext install github:t128n/switchblade-lungo
   ```

2. Install its helper program. `switchblade ext install` cannot install programs, so this is a separate step.

   macOS and Linux:

   ```sh
   curl -fsSL https://github.com/t128n/switchblade-lungo/releases/latest/download/install.sh | sh
   ```

   Windows, in PowerShell. Restart Switchblade afterwards:

   ```powershell
   irm https://github.com/t128n/switchblade-lungo/releases/latest/download/install.ps1 | iex
   ```

3. Allow it to work with your keyboard:

   - **macOS:** allow Accessibility for **Switchblade** in System Settings › Privacy & Security. Lungo uses that
     permission when Switchblade starts it.
   - **Windows:** nothing to do.
   - **Linux:** see [Linux](#linux).

4. Run **Toggle Text Expansion**, and type `:hello` somewhere. If you have no snippets yet, run
   **Edit Text Expansions** first, which writes a few.

To update, repeat steps 1 and 2. To remove it, turn it off, also at login, then run
`switchblade ext remove switchblade-lungo` and delete the program.

### Move from Espanso

Quit Espanso first, or both programs expand the same triggers. Then copy its `match` folder, or link to it:

```sh
mkdir -p ~/.config/switchblade-lungo
ln -s "$(espanso path config)/match" ~/.config/switchblade-lungo/match
switchblade-lungo check    # lists what Lungo does not support
```

### Linux

On X11, install `xclip`. On Wayland, install `wl-clipboard`. Lungo needs one of them for text that your keyboard layout
cannot type, such as emoji, and for long text.

Wayland does not let programs see keys in other windows, so Lungo reads the keyboard devices instead. You have to allow
that once, and then restart the computer:

```sh
sudo usermod -aG input "$USER"
echo 'KERNEL=="uinput", GROUP="input", MODE="0660", OPTIONS+="static_node=uinput"' | sudo tee /etc/udev/rules.d/60-lungo.rules
echo uinput | sudo tee /etc/modules-load.d/lungo.conf
```

This lets **every** program that you run read the keyboard, not only Lungo. If you do not want that, use
**Insert Expansion…**, which needs no permission.

## Snippets

Lungo reads every `.yml` file in this folder, and in the folders inside it:

| System | Folder |
| --- | --- |
| macOS, Linux | `~/.config/switchblade-lungo/match` |
| Windows | `%APPDATA%\switchblade-lungo\match` |

```yaml
matches:
  - trigger: ":mail"
    replace: |
      Hi $|$,

      Best regards

  - trigger: "teh"
    replace: "the"
    word: true
    propagate_case: true

  - trigger: ":ip"
    replace: "{{ip}}"
    vars:
      - name: ip
        type: shell
        params:
          cmd: "curl -s https://api.ipify.org"
```

| Part | Support |
| --- | --- |
| Triggers | `trigger`, `triggers`, `regex` with named groups |
| Options | `word`, `left_word`, `right_word`, `propagate_case`, `uppercase_style`, `label`, and `$|$` for the cursor |
| Variables | `date`, `clipboard`, `shell`, `script`, `random`, `echo`, `match`, and `global_vars` |
| Files | `imports`. A name that starts with `_` is only read if another file imports it |
| Not supported | `form`, `choice`, `html`, `markdown`, `image_path`, `locale` and `tz` of dates, and Espanso's `config` folder |

`shell` uses `bash`, or `powershell` on Windows. Name another one with `shell:`. A program has 10 seconds.

To leave some apps alone, create `config.yml` next to the `match` folder. Any part of the name of an app is enough. The
name is the bundle ID or title on macOS, the `.exe` file on Windows, and the window class on X11. Wayland does not tell
which app is in front.

```yaml
ignore_apps: [KeePassXC, com.1password.1password]
```

## How it works

One background process, the session, watches the keyboard. When the last letters are a trigger, it presses Backspace
for each of them and types the text. If you type on in the meantime, it types those letters again after the text. Text
that is long or has several lines goes through the clipboard, which gets its contents back afterwards.

The session keeps the last 256 bytes that you typed, in memory only. It forgets them when you click, press Enter or an
arrow key, or switch to another app. It does not write them to a file or send them anywhere. A shell command in a snippet
runs with your rights, so read snippets from other people before you use them.

| Files | Contents |
| --- | --- |
| `snippets.blood` | Reads the YAML files |
| `matching.blood` | Finds the trigger in the typed text |
| `render.blood`, `dates.blood` | Make the text to insert |
| `session.blood` | The background process |
| `main.blood`, `login.blood` | The commands |
| `host/` | What each system provides, behind `host.h`: watch keys, type, use the clipboard, show an icon |

Limits:

- A trigger does not expand when you end it with Enter or Tab, because by then the text may be sent.
- Password fields on macOS hide what you type from other programs. Windows and Linux do not, so use `ignore_apps` there.
- Windows does not let Lungo type into programs that run as administrator.
- On macOS and Wayland, Lungo holds your keyboard back for some milliseconds while it types.
- On Wayland with several keyboard layouts, Lungo uses the first one. Use a trigger that is the same on all of them.
- On Linux, a picture on the clipboard is lost when a snippet needs the clipboard for a character that the keyboard cannot type.

## Develop

You need [Blood](https://blood-lang.org/) 0.0.25, and on Linux the libraries in the first line of
`ci/linux-packages.txt`. To build and install from a checkout on macOS or Linux:

```sh
blood pkg fetch
blood check && blood test && blood lint
mkdir -p ~/.local/bin
blood build --release -o ~/.local/bin/switchblade-lungo
switchblade ext install .
```

CI types into a real app on each system: `ci/macos.sh`, `ci/windows.ps1`, `ci/linux-x11.sh` and `ci/linux-wayland.sh`.

### Release

[rel](https://github.com/t128n/rel) manages releases. Add a note with each change that users notice:

```sh
rel add "Fix the cursor position after a paste"    # -f for a feature, -b for a breaking change
```

On `main`, CI keeps a release pull request open. Merge it to publish.
