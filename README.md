# FrameFan

[![Release](https://img.shields.io/github/v/release/HresTonoseZ/software-vr-frame-fan)](https://github.com/HresTonoseZ/software-vr-frame-fan/releases/latest)
[![Build](https://github.com/HresTonoseZ/software-vr-frame-fan/actions/workflows/build.yml/badge.svg)](https://github.com/HresTonoseZ/software-vr-frame-fan/actions/workflows/build.yml)

Runs the **Steam Frame**'s fan your way, and gives it back to SteamVR the moment you say so.

![FrameFan](docs/home.png)

## About

SteamOS runs the Steam Frame's fan quietly and slowly. FrameFan lets you choose a fan curve instead: Quiet,
Balanced, Cool, Cold, Full speed, or your own.

- **Off is instant.** The switch in the window gives the fan back to SteamVR's own control at once, without
  closing anything. Closing the window does the same.
- **It cannot be set unsafe.** The fan never runs slower than a fixed safety floor and never stops: from 68 °C it
  runs at least as fast as SteamOS ever runs it, from 78 °C at about 80 %, from 85 °C at full speed.
- **Any doubt, SteamVR takes over.** A temperature sensor that cannot be read, a fan that does not keep its speed or
  does not turn, a window that hangs or crashes, SteamOS starting its fan service again: each gives the fan back to
  SteamVR's own control (at full speed for the moment in between, when something was lost track of).
- Live temperature and fan speed, and the curve with the safety floor, in the window.
- A Steam-style window with large controls and controller haptics. Open it from the **+** menu.
- **Start with the headset**: the window opens with your settings every time the headset starts.
- All settings are remembered between restarts.
- A JSON API, so other apps and scripts can control FrameFan.
- Update, roll back and uninstall from the window. SteamOS's own files are never changed, and uninstalling leaves
  nothing behind.

Setting the fan's speed needs root, so FrameFan has a small **fan service** that is installed once with the headset
password (the one set in Developer Mode). Everything else runs as your user, like FrameAwake and FrameFX.

Tested on a Steam Frame: taking the fan, the curves, the switch and closing the window (the fan goes back to
SteamVR at once).

Developer: **HresTonoseZ**

## Install

**On the headset:** switch to Desktop Mode, open **Konsole** and run

```bash
curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-frame-fan/main/packaging/get.sh | bash
```

It asks for the headset password once, for the fan service. Never set one? Run `passwd` in Konsole first.

**From a PC:** on the headset enable **Settings → System → Developer Mode** and SSH. Download the
[source code](https://github.com/HresTonoseZ/software-vr-frame-fan/archive/refs/heads/main.zip), double-click
**`Install.bat`** and enter the headset address (Enter = `frame.local`) and, once, the headset password.

Both install the [latest release](https://github.com/HresTonoseZ/software-vr-frame-fan/releases/latest).
After that, open **FrameFan** from the **+** menu.

- **Update:** About → Check for updates, or run `Install.bat` again. Your settings are kept. When an update brings a
  new fan service, the window shows the one command to run (the old service keeps working until then).
- **Roll back:** About → Go back to the previous version (kept after each update).
- **Uninstall:** About → Uninstall, or run `Uninstall.bat` on the PC. The fan service removes itself a minute later.

Every download is checked against the release's `.sha256`. An update puts the new version next to the old one and
switches over in one step, so a cut-off update leaves the old version working.

## Screenshots

| Custom curve | Developers |
|---|---|
| ![Custom curve](docs/curve.png) | ![Developers](docs/developers.png) |

## API

```bash
framefan status                      # settings, temperature, fan speed, who runs the fan
framefan enable | disable | toggle   # fan control on / off (off: SteamVR's own control, at once)
framefan set profile cool            # quiet, balanced, cool, cold, full or custom
framefan set custom 30,40,52,68,86   # the custom curve: PWM 30-98 at 45, 55, 65, 75 and 85 °C
framefan release                     # SteamVR runs the fan until the open window asks again
framefan autostart on | off          # open the window when the headset starts
framefan install-service             # is the fan service installed and current; the command to install it
framefan update [--install]          # check releases for a newer version / install it
framefan rollback                    # go back to the version before the last update
```

The command is `~/.local/bin/framefan`. Every command prints one JSON object; add `--pretty` to indent it.
On an error it prints `{"ok":false,"error":"..."}` and exits with code 1. Bad usage exits with code 2.
FrameFan runs the fan while its window is open: changes made through the API reach the fan at once through the open
window, and are kept for next time when it is closed. `control` in `status` says who runs the fan: `framefan`,
`steam` (SteamOS's own controller), `fallback` (see below) or `unknown` (the fan service is not running; then
SteamOS's controller has the fan as always).

## How it works

SteamOS runs the fan with `deckard-fan-control.service` (root), which writes the fan's speed, `pwm1` of the hwmon
device `slg4ax46073v`, from the CPU and GPU temperatures. FrameFan never changes that service or its files.

1. **The fan service** (`/etc/framefan/framefand.py`, run by `framefan-control.service`, Python standard library
   only) is the only part of FrameFan that runs as root. While nobody asks, it does nothing but read temperatures
   for the window: SteamOS's controller has the fan.
2. **The window asks every second.** It writes a small request, "on, with this curve" or "off", to
   `/run/framefan/ctl/request` (a folder only your user can write). The service acts on a request only if it is
   well-formed, owned by your user, a regular file, and **changed within the last 4 seconds**: a closed, crashed or
   hung window stops changing it, and the fan goes back to SteamOS's controller.
3. **Taking the fan** happens only when the fan and at least 4 CPU/GPU temperature sensors (one of them a GPU's)
   are found and read sanely, and no other service depends on SteamOS's fan service. The service then stops SteamOS's fan service, checks that it stopped, and starts no slower than SteamOS
   was running the fan.
4. **While FrameFan runs the fan**, every quarter of a second the service reads the temperatures (the hottest
   counts), takes your curve, raises it to the safety floor, and writes the speed (up smoothly, PWM 30 to 98 in about
   6 seconds, and at once from 78 °C; down by one step per half second), reading it back each time. The safety floor is part of the root-owned service, not of the request,
   so no request can lower it. Only `pwm1` is written: `pwm1_enable`, thermal trip points and the kernel's thermal
   limits are never touched, and the speed stays between PWM 30 (SteamOS's own minimum: the fan never stops) and 98.
5. **Giving the fan back** starts SteamOS's fan service and checks that it runs. It happens when the switch goes
   off, the window closes or stops answering, a request is not valid, a sensor fails 3 times in a row or reads
   nonsense, the fan does not keep the speed written (3 times) or reads 0 rpm at a speed it should turn, SteamOS
   starts its fan service itself (FrameFan does not fight it), systemctl gives no clear answer, or the service
   stops. While SteamOS has the fan, the service checks every 5 seconds that SteamOS's fan service really runs, and
   starts it if not. After an error FrameFan stays off until the switch is turned off and on again, so it never flips back and
   forth.
6. **If the service itself fails**: on a crash or a stop, systemd's `ExecStopPost` starts SteamOS's fan service; on
   a hang (30 s), systemd's watchdog kills it and does the same. When the service starts (also after a reboot) it first
   makes sure SteamOS's fan service runs.
7. **Fallback**: if SteamOS's fan service does not start again, the service keeps the fan on the safety floor itself
   (full speed if no temperature can be read) and tries to start it again every 10 seconds. If the service has to
   stop while SteamOS's does not run, it leaves the fan at full speed. When the headset shuts down, it leaves the
   fan as SteamOS's own controller does when it stops (PWM 55, more if still hot).

The safety floor (PWM, 98 = full speed):

| Temperature | ≤ 50 °C | 60 °C | 68 °C | 78 °C | ≥ 85 °C |
|---|---|---|---|---|---|
| Lowest speed | 30 | 45 | 55 (SteamOS's highest) | 78 | 98 |

While the headset is plugged in (or when that cannot be read), the lowest speed is 40, as with SteamOS's own
controller.

FrameFan works while its window is open. **Start with the headset** adds a systemd user service that is bound to
`steamvr.service`: it opens the window with your settings when the headset starts. Closing the window turns
FrameFan off until the next start.

## Files on the headset

| Path | What |
|---|---|
| `~/.local/share/framefan/app/` | the program; an update replaces it as a whole |
| `~/.local/share/framefan/app.previous/` | the version before the last update, for a rollback |
| `~/.local/share/framefan/user/` | settings |
| `~/.local/share/applications/framefan.desktop` | the **+** menu entry |
| `~/Desktop/FrameFan.desktop` | desktop shortcut |
| `~/.local/bin/framefan` | the API command |
| `~/.config/systemd/user/framefan-autostart.service` | only with **Start with the headset** |
| `/etc/framefan/` | the fan service (root): `framefand.py`, `uninstall-root.sh`, `framefan.conf` (your user) |
| `/etc/systemd/system/framefan-control.service` | starts the fan service at boot |
| `/run/framefan/` | the fan service's status and the request folder (RAM) |

Names: **FrameFan** where you read it (window, menu, shortcut), `framefan` for files, commands and services.
The read-only system partition is never touched. Uninstalling removes all of the above: the program at once, the
fan service a minute later by itself (or at once with `sudo bash /etc/framefan/uninstall-root.sh`).

## Repository

| Path | What |
|---|---|
| `src/` | core: config, curves, the request and the service's status (`core.cpp`), autostart, the API (`main.cpp`) |
| `root/` | the fan service (`framefand.py`), its unit, `install-root.sh`, `uninstall-root.sh` |
| `panel/` | the window |
| `tools/` | `make_icon.py`: the icon, in one style with the other Frame apps' |
| `packaging/` | `get.sh`, `install.sh`, `uninstall.sh`, `update.sh`, `package.sh`, `deploy.ps1`, `build.ps1` |
| `tests/` | unit tests; `test_framefand.py` runs the fan service against a simulated fan, sensors and systemd |
| `docs/` | screenshots |

CI builds and tests every push.

A version tag (`vX.Y.Z`, matching the version in the source) publishes a **release**. The installers and in-app
updates use the latest release.

Local builds:
- `bash packaging/package.sh` builds natively on aarch64.
- `packaging\build.ps1` builds with Docker.
- `packaging\deploy.ps1 -FromSource` builds this checkout on the headset, installs it and deletes the sources and
  the build (in `~/.cache`) afterwards, also when the build fails.

The scripts in `packaging/` are the same in FrameAwake, FrameFan, FrameFX and FrameHands apart from the app's names and
the part of `install.sh` marked as the app's own.

`framefan --snapshot out.png [page]` renders the window without a display.

## The Frame apps

| App | What it does |
|---|---|
| [FrameAwake](https://github.com/HresTonoseZ/software-vr-frame-awake) | Keeps the headset awake when you take it off |
| [FrameFan](https://github.com/HresTonoseZ/software-vr-frame-fan) | Runs the fan your way, never below a safety floor |
| [FrameFX](https://github.com/HresTonoseZ/software-vr-frame-fx) | Sharpness, colour and levels for the whole image |
| [FrameHands](https://github.com/HresTonoseZ/software-vr-frame-hands) | Hand tracking with the headset's own cameras |

The same window, install, updates and JSON API in all four.
