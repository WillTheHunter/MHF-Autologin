# MHF Auto-Login

A tiny `winmm.dll` for the Monster Hunter Frontier launcher. Drop it next to `mhf.exe` and the launcher's **name** and **password** boxes are filled in for you on every start. There is nothing to run and nothing to keep open.

> **Status: experimental.** The DLL builds and its logic is checked, but it has not been verified against every launcher build. If nothing gets filled, turn on `log` (see below) and open an issue with the log.

## Features

- Fills in the saved name and password when the launcher appears. You still press **Login** yourself.
- Remembers your login: when the launcher closes, the last name and password it showed are saved. Pasted passwords work too.
- Password is stored encrypted for your Windows account (DPAPI), never in plain text.
- Runs inside the game process, so it works even though `mhf.exe` runs as Administrator. No startup entry, no background program.
- Writes nothing but its own `.ini` (and an optional `.log`).

## Install

1. Download `winmm.dll` from the [Releases](https://github.com/WillTheHunter/MHF-Autologin/releases) page.
2. Copy it into the game folder, next to `mhf.exe`.
3. Start the game. `mhf_autologin.ini` is created next to the DLL on the first start.
4. Log in once as usual (or type your name and password into the ini). From the next start, the launcher is filled in automatically.

**Wine / Proton (Linux):** tell Wine to use the DLL from the game folder, for example `WINEDLLOVERRIDES="winmm=n,b"` in the game's launch options.

**Uninstall:** delete `winmm.dll` (and `mhf_autologin.ini`). If the game ever fails to start after installing, do this first.

## How it works

`mhf.exe` imports `WINMM.dll`, so Windows loads a `winmm.dll` from the game folder before the system one. This DLL forwards every winmm function to the real system `winmm.dll` and starts one small thread in the game process. That thread waits for the launcher's edit controls (the name box, which may be a drop-down, and the password box), writes the saved login into them once each, and later reads them back to remember what you typed. Because it lives in the game's own process, Windows' Administrator isolation does not get in the way.

## Configuration

`mhf_autologin.ini`, next to the DLL. Edit it while the game is closed.

```ini
[autologin]
enabled = true        ; false turns everything off
remember = true       ; save the login you type in the launcher
exe = mhf.exe         ; only these exe names are active (comma list)
delay = 1             ; seconds to wait before looking for the launcher
window_wait = 120     ; how long to wait for the launcher, in seconds
user_field = 0        ; 0 = the box above the password box; otherwise the number of the box (see the log)
log = false           ; true writes mhf_autologin.log (never contains the password)

[credentials]
user =
password =
```

A plain-text password typed into the ini is encrypted the next time the game starts.

## Troubleshooting

Set `log = true`, start the game once, and look at `mhf_autologin.log`. It lists the edit boxes that were found and what was done with them.

| Problem | What to try |
| --- | --- |
| Nothing is filled | Check the log. If no boxes are listed, the launcher uses a custom control; open an issue with the log. |
| Name lands in the wrong box | Set `user_field` to the number of the right box from the log. |
| Game does not start | Delete `winmm.dll`. Please report it. |
| Antivirus warning | Any `winmm.dll` next to an exe can trigger one. The full source is in [`source/`](source/). |

## Building

The DLL is 32-bit and is built with [Zig](https://ziglang.org/)'s C compiler:

```sh
pip install ziglang
python -m ziglang cc -target x86-windows-gnu -shared -O2 -s -nostartfiles \
  -Wl,--entry=DllMain@12 -o winmm.dll winmm_autologin.c winmm.def \
  -lcrypt32 -luser32 -lkernel32
```

`winmm_stubs.inc` and `winmm.def` hold one generated jump stub per winmm export.

## Privacy

Your login never leaves your PC. The DLL makes no network connections; it only reads and writes `mhf_autologin.ini` in the game folder. Do not share that file or your log if you typed a plain-text password into it.

## Credits

Made by **WillTheHunter**. Written with AI assistance (Claude by Anthropic) and reviewed by the author.

This is an unofficial fan tool and is not affiliated with or endorsed by Capcom. *Monster Hunter* and *Monster Hunter Frontier* belong to their respective owners.
