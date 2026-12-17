#!/usr/bin/env bash
# FrameFan installer for the Steam Frame. Run from the unpacked package:
#   bash install.sh                            install or update (settings are kept)
#   bash install.sh --rollback                 go back to the version before the last update
#   bash install.sh --uninstall [--keep-settings]   remove FrameFan (uninstall.sh does the same)
#   add --restart to open the window afterwards (in-app update and rollback do)
#
# What FrameFan puts in your home, and nothing else (--uninstall removes all of it):
#   ~/.local/share/framefan/app/               the program, replaced as a whole on update
#   ~/.local/share/framefan/app.previous/      the version before, for --rollback
#   ~/.local/share/framefan/user/              settings
#   ~/.local/share/applications/framefan.desktop   launcher (Steam Frame "+" menu, app menu)
#   ~/Desktop/FrameFan.desktop                 desktop shortcut
#   ~/.local/bin/framefan                      the API command (link into app/)
#   ~/.config/systemd/user/framefan-autostart.service   only with "Start with the headset"
#   $XDG_RUNTIME_DIR/framefan/                 locks in RAM, gone after reboot
# Setting the fan's speed needs root, so FrameFan also has a fan service, installed with sudo by
# app/root/install-root.sh (this script runs it when there is a terminal to ask for the password)
# and listed there. It removes itself a minute after the program is gone.
# Names: "FrameFan" where people read it (window, menu, desktop shortcut),
# "framefan" for files, folders, commands and services.
# The read-only system partition is never touched.
#
# This file is the same in FrameAwake, FrameFan, FrameFX and FrameHands except for the part marked
# "FrameFan only" below.
set -euo pipefail

# ---------------------------------------------------------------- the app --
APP=framefan
NAME=FrameFan
EXE=framefan
PACKAGE_FILES="framefan icon.png install.sh uninstall.sh update.sh VERSION root/framefand.py root/framefan-control.service root/install-root.sh root/uninstall-root.sh"
GENERIC_NAME="Fan control"
COMMENT="Runs the Steam Frame's fan your way, safely"
CATEGORIES="Utility;"

# ------------------------------------------------------------------ paths --
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
DATA="$DATA_HOME/$APP"
PROG="$DATA/app"
PREV="$DATA/app.previous"
USER_DIR="$DATA/user"
LOGS="$DATA/logs"
APP_LAUNCHER="$DATA_HOME/applications/$APP.desktop"
DESKTOP_DIR="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")"
DESKTOP_LAUNCHER="$DESKTOP_DIR/$NAME.desktop"
CLI_LINK="$HOME/.local/bin/$APP"
UNIT_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
UNIT="$APP-autostart.service"
RUNTIME="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/$APP"
BUILD_LEFTOVERS="$HOME/.cache/$APP-build."  # deploy.ps1 -FromSource, if it was cut off

# -------------------------------------------------------- FrameFan only --
ROOT_ETC=/etc/framefan
app_migrate() { :; }

# A terminal sudo can ask the password in (Konsole, get.sh); not the in-app updater, not deploy.ps1's
# first ssh (it runs install-root.sh in a terminal of its own afterwards).
have_tty() { [ -z "${FRAMEFAN_NO_SUDO:-}" ] && { : </dev/tty; } 2>/dev/null; }

# The fan service: installed or updated when it is missing or not the one in this package.
app_after_install() {
  case "$("$PROG/$EXE" install-service 2>/dev/null || true)" in *'"current":true'*) return 0 ;; esac
  if have_tty; then
    say "FrameFan's fan service sets the fan's speed, which needs root: enter the headset password once."
    say "(Never set one? Press Ctrl+C, run passwd, and run this again.)"
    if sudo bash "$PROG/root/install-root.sh" "$(id -un)" </dev/tty; then return 0; fi
    say "The fan service was not installed. SteamVR keeps running the fan."
  fi
  INSTALL_NOTE="To let FrameFan run the fan, install its fan service once (Konsole): sudo bash $PROG/root/install-root.sh"
}

# Before anything is removed: the fan goes back to SteamOS's own controller now.
app_before_uninstall() {
  [ -x "$PROG/$EXE" ] && "$PROG/$EXE" release >/dev/null 2>&1 || true
}

# The fan service removes itself a minute after the program is gone; with a terminal, now.
app_uninstall_extra() {
  [ -e "$ROOT_ETC/uninstall-root.sh" ] || return 0
  if have_tty && sudo bash "$ROOT_ETC/uninstall-root.sh" </dev/tty; then return 0; fi
  UNINSTALL_NOTE="$UNINSTALL_NOTE FrameFan's fan service removes itself within a minute."
}

app_option() { return 1; }  # no options of its own

UNINSTALL_NOTE="SteamOS's own controller runs the fan."
INSTALL_NOTE=""
# ------------------------------------------------------- end of FrameFan only --

say() { echo "$*"; }
notify() { command -v notify-send >/dev/null && notify-send -i dialog-information "$NAME" "$1" 2>/dev/null || true; }
autostart_enabled() { [ -e "$UNIT_DIR/steamvr.service.wants/$UNIT" ]; }

# SIGTERM: the window closes cleanly (and the autostart service with it).
stop_app() {
  pkill -TERM -x "$EXE" 2>/dev/null || true
  for _ in $(seq 1 50); do pgrep -x "$EXE" >/dev/null || break; sleep 0.1; done
}

# Opens the window again. With "Start with the headset" the autostart service
# (started again by finish) opens it itself; a second window would close the first.
restart_app() {
  if autostart_enabled && systemctl --user is-active --quiet steamvr.service 2>/dev/null; then return 0; fi
  [ -x "$PROG/$EXE" ] && { setsid "$PROG/$EXE" >/dev/null 2>&1 < /dev/null & }
  return 0
}

# Launchers: the app menu entry (the Steam Frame "+" menu lists it) and a desktop shortcut.
write_launchers() {
  mkdir -p "$(dirname "$APP_LAUNCHER")"
  cat > "$APP_LAUNCHER" <<EOF
[Desktop Entry]
Type=Application
Name=$NAME
GenericName=$GENERIC_NAME
Comment=$COMMENT
Exec=$PROG/$EXE
Icon=$PROG/icon.png
StartupWMClass=$NAME
Terminal=false
Categories=$CATEGORIES
StartupNotify=false
EOF
  chmod 644 "$APP_LAUNCHER"
  rm -f "$DESKTOP_DIR/$APP.desktop"  # the lower-case name some versions used
  if [ -d "$DESKTOP_DIR" ]; then
    cp "$APP_LAUNCHER" "$DESKTOP_LAUNCHER"
    chmod 755 "$DESKTOP_LAUNCHER"  # KDE only runs executable desktop files
    command -v gio >/dev/null && gio set "$DESKTOP_LAUNCHER" metadata::trusted true 2>/dev/null || true
  fi
  mkdir -p "$(dirname "$CLI_LINK")"
  ln -sfn "$PROG/$EXE" "$CLI_LINK"
}

# Everything in the data folder that is not app/, app.previous/, user/ or logs/
# is a program file of the layout before app/ existed.
remove_old_layout() {
  find "$DATA" -mindepth 1 -maxdepth 1 ! -name app ! -name app.previous ! -name user ! -name logs \
    -exec rm -rf {} +
}

# After the program changed: launchers, the app's own steps, and the autostart
# unit rewritten for the program now in app/.
finish() {
  write_launchers
  app_after_install
  if autostart_enabled; then
    "$PROG/$EXE" autostart on >/dev/null 2>&1 || true
    # stop_app ended the autostart service too (same program), and "autostart on" leaves an enabled one alone:
    # start it again while SteamVR runs, or the window stays closed until SteamVR restarts.
    if systemctl --user is-active --quiet steamvr.service 2>/dev/null; then
      systemctl --user start --no-block "$UNIT" 2>/dev/null || true
    fi
  fi
}

install_app() {
  local f
  for f in $PACKAGE_FILES; do
    [ -e "$SRC/$f" ] || { echo "The package is missing $f" >&2; exit 1; }
  done
  if [ "$(uname -m)" != "aarch64" ]; then
    echo "Warning: this is not aarch64 ($(uname -m)). The package is built for the Steam Frame." >&2
  fi
  stop_app
  # Leftovers of a cut-off build from source; the one this runs from is deleted by deploy.ps1.
  for f in "$BUILD_LEFTOVERS"*; do
    case "$SRC/" in "$f"/*) ;; *) rm -rf "$f" ;; esac
  done
  mkdir -p "$DATA" "$USER_DIR" "$LOGS"
  app_migrate

  # The new version is copied next to the old one and then swapped in with one
  # rename, so an interrupted update leaves the old version working.
  rm -rf "$DATA/app.new"
  cp -a "$SRC/." "$DATA/app.new"
  if [ -d "$PROG" ]; then
    if mv --exchange "$DATA/app.new" "$PROG" 2>/dev/null; then
      rm -rf "$PREV"
      mv "$DATA/app.new" "$PREV"
    else
      rm -rf "$PREV"
      mv "$PROG" "$PREV"
      mv "$DATA/app.new" "$PROG"
    fi
  else
    mv "$DATA/app.new" "$PROG"
  fi
  # Updating from a version before the app/ layout: its updater reopens the
  # window from the old path, which remove_old_layout deletes, so open it here.
  local from_old_updater=0
  if [ -e "$DATA/$EXE" ] && ps -o args= -p "$PPID" 2>/dev/null | grep -q 'update\.sh.*--restart'; then
    from_old_updater=1
  fi
  remove_old_layout
  finish
  [ "$from_old_updater" = 1 ] && restart_app
  say "$NAME $(cat "$PROG/VERSION") installed: $PROG"
  [ -d "$PREV" ] && say "Previous version kept for rollback: $(cat "$PREV/VERSION" 2>/dev/null || echo '?')"
  say "Open $NAME from the + menu. API: $CLI_LINK help"
  [ -n "$INSTALL_NOTE" ] && say "$INSTALL_NOTE"
  return 0
}

rollback() {
  [ -d "$PREV" ] || { echo "There is no previous version to go back to." >&2; exit 1; }
  stop_app
  if ! mv --exchange "$PREV" "$PROG" 2>/dev/null; then
    mv "$PROG" "$DATA/app.swap" && mv "$PREV" "$PROG" && mv "$DATA/app.swap" "$PREV"
  fi
  finish
  say "$NAME is back at version $(cat "$PROG/VERSION" 2>/dev/null || echo '?')."
  notify "Back at version $(cat "$PROG/VERSION" 2>/dev/null || echo '?')"
}

uninstall() {
  local keep_settings="$1"
  [ -x "$PROG/$EXE" ] && "$PROG/$EXE" autostart off >/dev/null 2>&1 || true
  stop_app
  app_before_uninstall
  # The autostart unit, also when the program was already gone.
  if [ -e "$UNIT_DIR/$UNIT" ] || [ -L "$UNIT_DIR/steamvr.service.wants/$UNIT" ]; then
    systemctl --user stop "$UNIT" 2>/dev/null || true
    rm -f "$UNIT_DIR/steamvr.service.wants/$UNIT" "$UNIT_DIR/$UNIT"
    systemctl --user daemon-reload 2>/dev/null || true
  fi
  rm -f "$APP_LAUNCHER" "$DESKTOP_LAUNCHER" "$DESKTOP_DIR/$APP.desktop"
  if [ -L "$CLI_LINK" ]; then
    case "$(readlink "$CLI_LINK")" in "$DATA"/*) rm -f "$CLI_LINK" ;; esac
  fi
  app_uninstall_extra
  rm -rf "$RUNTIME" "/tmp/$APP-$(id -u)" "$BUILD_LEFTOVERS"*
  if [ "$keep_settings" = 1 ] && [ -d "$USER_DIR" ]; then
    find "$DATA" -mindepth 1 -maxdepth 1 ! -name user -exec rm -rf {} +
    say "$NAME removed. Settings kept in $USER_DIR."
  else
    rm -rf "$DATA"
    say "$NAME removed completely."
  fi
  # Folders the app may have been the first to create: removed only when empty.
  rmdir "$UNIT_DIR/steamvr.service.wants" "$(dirname "$CLI_LINK")" 2>/dev/null || true
  [ -n "$UNINSTALL_NOTE" ] && say "$UNINSTALL_NOTE"
  notify "$NAME removed. $UNINSTALL_NOTE"
}

restart=0 action=install keep=0
for arg in "$@"; do
  case "$arg" in
    --restart) restart=1 ;;
    --rollback) action=rollback ;;
    --uninstall) action=uninstall ;;
    --keep-settings) keep=1 ;;
    *) app_option "$arg" && exit 0
       echo "usage: $0 [--rollback|--uninstall [--keep-settings]] [--restart]" >&2
       exit 2 ;;
  esac
done
case "$action" in
  install) install_app ;;
  rollback) rollback ;;
  uninstall) uninstall "$keep"; exit 0 ;;
esac
if [ "$restart" = 1 ]; then restart_app; fi
exit 0
