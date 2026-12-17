#!/usr/bin/env bash
# Removes FrameFan's fan service and gives the fan back to SteamOS's own controller.
#   sudo bash /etc/framefan/uninstall-root.sh
# The service also runs this itself (--self) a minute after FrameFan was uninstalled, so
# uninstalling from the window leaves nothing behind without asking for the password.
# Everything is in a function: bash has read it all before the file is deleted.
set -uo pipefail

main() {
  [ "$(id -u)" = 0 ] || { echo "Run it with sudo: sudo bash $0" >&2; exit 1; }
  local locked=0 arg
  for arg in "$@"; do [ "$arg" = --locked ] && locked=1; done
  if [ "$locked" = 0 ]; then
    exec 9>/run/framefan-install.lock
    flock -w 60 9 || true  # removing goes ahead even if another run hangs
  fi

  # Stopping it hands the fan back (its ExecStopPost starts SteamOS's controller).
  systemctl disable --now framefan-control.service >/dev/null 2>&1 || true
  rm -f /etc/systemd/system/framefan-control.service /etc/systemd/system/multi-user.target.wants/framefan-control.service
  systemctl daemon-reload || true
  systemctl reset-failed framefan-control.service >/dev/null 2>&1 || true

  systemctl start deckard-fan-control.service || true
  local ok=1 i
  for i in $(seq 1 40); do
    systemctl is-active --quiet deckard-fan-control.service && { ok=0; break; }
    sleep 0.25
  done

  rm -rf /etc/framefan /etc/framefan.new /run/framefan
  rm -f /run/framefan-install.lock
  if [ "$ok" = 0 ]; then
    echo "FrameFan's fan service removed. SteamOS's own controller has the fan."
  else
    echo "FrameFan's fan service removed, but SteamOS's fan service is not running:" >&2
    echo "  sudo systemctl start deckard-fan-control   (a reboot starts it too)" >&2
  fi
  return $ok
}

main "$@"
