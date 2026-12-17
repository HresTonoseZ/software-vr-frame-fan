#!/usr/bin/env bash
# Installs or updates FrameFan's fan service: the one part of FrameFan that runs as root.
#   sudo bash ~/.local/share/framefan/app/root/install-root.sh
# install.sh asks for it (Konsole or Install.bat); the window tells you when it is needed.
#
# What it puts on the headset, and nothing else (uninstall-root.sh removes all of it):
#   /etc/framefan/framefand.py                    the service (Python, standard library only)
#   /etc/framefan/uninstall-root.sh               its uninstaller
#   /etc/framefan/framefan.conf                   your user, so it accepts requests from you only
#   /etc/systemd/system/framefan-control.service  starts it at boot
#   /run/framefan/                                its status and the request folder, in RAM
# SteamOS's own files are never changed: its fan service is only stopped while FrameFan has the
# fan, and started again whenever FrameFan lets go. Nothing is installed unless this is a Steam
# Frame with the fan and the fan service this was made for.
set -Eeuo pipefail

main() {
  local SRC ETC UNIT_SRC UNIT user uid home
  SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  ETC=/etc/framefan
  UNIT=/etc/systemd/system/framefan-control.service
  UNIT_SRC="$SRC/framefan-control.service"

  [ "$(id -u)" = 0 ] || { echo "Run it with sudo: sudo bash $0" >&2; exit 1; }
  user="${1:-${SUDO_USER:-}}"
  [ -n "$user" ] && [ "$user" != root ] || { echo "Run it with sudo from your own user (steamos)." >&2; exit 1; }
  uid="$(id -u "$user")"
  home="$(getent passwd "$user" | cut -d: -f6)"
  [ "$uid" -ge 1000 ] && [ -d "$home" ] || { echo "$user is not a normal user." >&2; exit 1; }

  # This Steam Frame, and nothing else.
  local fans=0 d
  for d in /sys/class/hwmon/hwmon*; do
    [ "$(cat "$d/name" 2>/dev/null)" = slg4ax46073v ] && fans=$((fans + 1))
  done
  [ "$fans" = 1 ] || { echo "The Steam Frame's fan (hwmon slg4ax46073v) was not found: nothing installed." >&2; exit 1; }
  [ "$(systemctl show -p LoadState --value deckard-fan-control.service 2>/dev/null)" = loaded ] ||
    { echo "SteamOS's fan service (deckard-fan-control) was not found: nothing installed." >&2; exit 1; }
  [ -x /usr/bin/python3 ] || { echo "python3 was not found: nothing installed." >&2; exit 1; }
  local f
  for f in framefand.py uninstall-root.sh framefan-control.service; do
    [ -f "$SRC/$f" ] || { echo "The package is missing root/$f" >&2; exit 1; }
  done
  exec 9>/run/framefan-install.lock
  flock -w 60 9 || { echo "Another install or uninstall is running." >&2; exit 1; }

  # Root runs only root-owned copies from here on (the package folder is yours to write).
  local UNDO=/run/framefan-uninstall-root.sh
  rm -rf "$ETC.new"
  mkdir -m 755 "$ETC.new"
  install -m 644 -o root -g root "$SRC/framefand.py" "$ETC.new/framefand.py"
  install -m 755 -o root -g root "$SRC/uninstall-root.sh" "$ETC.new/uninstall-root.sh"
  install -m 644 -o root -g root "$UNIT_SRC" "$ETC.new/framefan-control.service"
  install -m 700 -o root -g root "$SRC/uninstall-root.sh" "$UNDO"
  /usr/bin/python3 -I "$ETC.new/framefand.py" --selftest >/dev/null ||
    { rm -rf "$ETC.new" "$UNDO"; echo "framefand.py does not run on this Python: nothing installed." >&2; exit 1; }

  # From here on a failure removes what was installed; SteamOS's controller keeps the fan.
  trap 'echo "Installing the fan service FAILED; removing it again." >&2; bash "$UNDO" --locked >&2 || true; rm -f "$UNDO"' ERR

  # A running older version lets go of the fan first (its ExecStopPost starts SteamOS's controller).
  systemctl stop framefan-control.service 2>/dev/null || true

  printf 'user=%s\nuid=%s\nhome=%s\napp=%s/.local/share/framefan/app\n' "$user" "$uid" "$home" "$home" \
    >"$ETC.new/framefan.conf"
  chmod 644 "$ETC.new/framefan.conf"
  chown -R root:root "$ETC.new"
  mv "$ETC.new/framefan-control.service" "$UNIT.new"
  rm -rf "$ETC"
  mv "$ETC.new" "$ETC"
  mv -f "$UNIT.new" "$UNIT"

  systemctl daemon-reload
  systemctl reset-failed framefan-control.service 2>/dev/null || true
  systemctl enable --now framefan-control.service

  # It must be up, have the fan with SteamOS, and answer.
  local ok=0 i
  for i in $(seq 1 40); do
    if systemctl is-active --quiet framefan-control.service &&
       systemctl is-active --quiet deckard-fan-control.service &&
       [ -f /run/framefan/status.json ] && [ "$(stat -c %u /run/framefan/ctl 2>/dev/null)" = "$uid" ]; then
      ok=1
      break
    fi
    sleep 0.25
  done
  [ "$ok" = 1 ] || false  # the ERR trap removes it again

  trap - ERR
  rm -f "$UNDO"
  echo "FrameFan's fan service is installed ($(/usr/bin/python3 -I "$ETC/framefand.py" --selftest))."
  echo "SteamOS's own controller has the fan until you turn fan control on in the FrameFan window."
}

main "$@"
