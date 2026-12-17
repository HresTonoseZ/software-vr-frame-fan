#!/usr/bin/python3 -I
"""framefand: FrameFan's fan service, the only part of FrameFan that runs as root.

Installed as /etc/framefan/framefand.py and run by framefan-control.service. It reads nothing but
its own config (root-owned), the hardware (sysfs) and one small request file the FrameFan window
writes, and it writes nothing but the fan's pwm1 and its own status in /run/framefan.

Valve's controller (deckard-fan-control.service) owns the fan unless ALL of this holds:
  * the FrameFan window asks for it: a valid request with "on 1" whose content changed in the last
    few seconds (the window rewrites it every second; a closed, crashed or hung window stops that);
  * the fan (hwmon "slg4ax46073v") and enough CPU/GPU temperature sensors are found and read sanely;
  * Valve's service stopped when asked and stays stopped;
  * every value written to pwm1 reads back.
Anything else hands the fan back to Valve at once: the switch in the window, closing the window,
a bad request, a sensor or fan problem, SteamOS starting its service again, SIGTERM, a crash
(systemd's ExecStopPost starts Valve's service), a hang (systemd's watchdog, then the same).

While FrameFan drives the fan, its speed is never below a fixed safety floor (FLOOR below) that is
part of this root-owned file: from 72 C on the fan turns at least as fast as Valve's controller ever
runs it (PWM 55, from 68 C on), from 78 C at about 80 %, from 85 C at full speed. The fan never stops (PWM 30 is
Valve's own minimum) and is never driven above PWM 98. Only pwm1 is written: pwm1_enable, thermal
trip points and the kernel's thermal limits are never touched.

  framefand.py                 run (as framefan-control.service does)
  framefand.py --selftest      check this file runs on this Python; touches nothing
Test options (root only can pass them, through the unit): --sysfs --run --conf --systemctl --charger --tick
"""
import argparse
import json
import math
import os
import re
import signal
import socket
import stat
import subprocess
import sys
import time

VERSION = "1.0.1"
PROTOCOL = 1

FAN_HWMON = "slg4ax46073v"
VALVE_UNIT = "deckard-fan-control.service"
PWM_MIN = 30   # Valve's fan_min_speed: the fan never goes slower
PWM_MIN_CHARGING = 40  # Valve's fan_charging_min_speed: plugged in (or when that cannot be read)
PWM_MAX = 98   # the highest value used on this fan
# The safety floor: (temperature C, minimum PWM), linear in between, flat outside.
FLOOR = ((50, 30), (60, 45), (68, 55), (78, 78), (85, 98))
SENSOR_RE = re.compile(r"^(cpu|cpuss|gpu|gpuss)[a-z0-9_-]*[_-]thermal$")
MIN_SENSORS = 4          # fewer CPU/GPU sensors than this: FrameFan does not take the fan
SENSOR_FAILS = 3         # consecutive bad reads of one sensor: hand back
TEMP_SANE = (-20.0, 150.0)
HEARTBEAT_S = 4.0        # the window's request must change at least this often
DECREASE_EVERY_S = 0.5   # the fan slows down by 1 PWM per this
RAMP_UP_STEP = 3         # ... and speeds up by at most this per tick (PWM 30 to 98 in about 6 s), so it sounds smooth
RAMP_FREE_C = 78.0       # from this temperature on it speeds up at once (the floor is at about 80 % here)
VALVE_STOP_PWM = 55      # what SteamOS's own controller sets when it stops (its highest speed)
REASSERT_S = 1.0         # pwm1 is written (and read back) again this often even if unchanged
READBACK_TOLERANCE = 2
READBACK_FAILS = 3
STALL_S = 8.0            # commanded >= 45 but the tachometer reads 0 this long: hand back
VALVE_CHECK_S = 2.0
FALLBACK_RETRY_S = 10.0
VALVE_IDLE_CHECK_S = 5.0  # while SteamOS has the fan: is its service really running?
VALVE_BAD_S = 30.0        # not running this long: FrameFan keeps the fan safe itself (fallback)
TAKEOVER_GAP_S = 3.0
UNINSTALL_AFTER_S = 60.0
SYSTEMCTL_TIMEOUT = 5
REQUEST_MAX = 4096


def log(msg):
    print(msg, flush=True)


def interp(points, t):
    if t <= points[0][0]:
        return float(points[0][1])
    for (t0, p0), (t1, p1) in zip(points, points[1:]):
        if t <= t1:
            return p0 + (p1 - p0) * (t - t0) / float(t1 - t0)
    return float(points[-1][1])


def floor_pwm(t):
    return interp(FLOOR, t)


def target_pwm(curve, t, charging=False):
    """What FrameFan commands at temperature t: the user's curve, never under the floor, in range."""
    v = max(interp(curve, t), floor_pwm(t), PWM_MIN_CHARGING if charging else PWM_MIN)
    return int(min(PWM_MAX, max(PWM_MIN, math.ceil(v - 1e-9))))  # rounded up


def parse_curve(text):
    """'40:30 50:38 ...' -> [(40, 30), (50, 38), ...], or None if anything is off."""
    pts = []
    for item in text.split():
        m = re.fullmatch(r"(\d{1,3}):(\d{1,3})", item)
        if not m:
            return None
        pts.append((int(m.group(1)), int(m.group(2))))
    if not 2 <= len(pts) <= 8:
        return None
    for i, (t, p) in enumerate(pts):
        if not (20 <= t <= 100 and PWM_MIN <= p <= PWM_MAX):
            return None
        if i and (t < pts[i - 1][0] + 2 or p < pts[i - 1][1]):
            return None  # temperatures rise by 2 C or more, speeds never fall
    return pts


def parse_request(data):
    """The window's request. Returns ('off'|'on', curve, seq) or None if invalid."""
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError:
        return None
    lines = [l for l in text.split("\n") if l.strip()]
    if not lines or lines[0].strip() != "framefan %d" % PROTOCOL:
        return None
    kv = {}
    for l in lines[1:]:
        k, _, v = l.strip().partition(" ")
        if k not in ("seq", "on", "curve") or k in kv:
            return None
        kv[k] = v.strip()
    if kv.get("on") not in ("0", "1") or not re.fullmatch(r"\d{1,19}", kv.get("seq", "")):
        return None
    if kv["on"] == "0":
        return ("off", None, kv["seq"])
    curve = parse_curve(kv.get("curve", ""))
    if curve is None:
        return None
    return ("on", curve, kv["seq"])


class Systemd:
    def __init__(self, systemctl):
        self.cmd = systemctl
        sock = os.environ.get("NOTIFY_SOCKET", "")
        self.notify_addr = ("\0" + sock[1:]) if sock.startswith("@") else sock

    def run(self, *args):
        try:
            r = subprocess.run([self.cmd] + list(args), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=SYSTEMCTL_TIMEOUT, text=True)
            return r.returncode, r.stdout.strip()
        except (OSError, subprocess.SubprocessError) as e:
            return 255, str(e)

    def state(self, unit):
        rc, out = self.run("is-active", unit)
        out = out.splitlines()[-1].strip() if out else ""
        return out or "unknown"

    def loaded(self, unit):
        rc, out = self.run("show", "-p", "LoadState", "--value", unit)
        return rc == 0 and out.strip() == "loaded"

    def notify(self, msg):
        if not self.notify_addr:
            return
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
            try:
                s.connect(self.notify_addr)
                s.send(msg.encode())
            finally:
                s.close()
        except OSError:
            pass


class Hardware:
    def __init__(self, sysfs):
        self.sysfs = sysfs
        self.sensors = []       # (name, path)
        self.fails = {}
        self.scanned = -1e9
        self.fan_dir = None
        self.fan_count = 0

    def _read_int(self, path):
        with open(path) as f:
            return int(f.read().strip())

    def find_fan(self):
        base = os.path.join(self.sysfs, "class/hwmon")
        found = []
        try:
            entries = sorted(os.listdir(base))
        except OSError:
            entries = []
        for e in entries:
            d = os.path.join(base, e)
            try:
                with open(os.path.join(d, "name")) as f:
                    if f.read().strip() == FAN_HWMON:
                        found.append(d)
            except OSError:
                continue
        self.fan_count = len(found)
        self.fan_dir = found[0] if len(found) == 1 else None
        return self.fan_dir

    def fan_ok(self):
        """The fan device we found still is the fan (hwmon numbers can change)."""
        if not self.fan_dir:
            return False
        try:
            with open(os.path.join(self.fan_dir, "name")) as f:
                return f.read().strip() == FAN_HWMON
        except OSError:
            return False

    def read_pwm(self):
        return self._read_int(os.path.join(self.fan_dir, "pwm1"))

    def write_pwm(self, v):
        v = int(v)
        if not PWM_MIN <= v <= PWM_MAX:  # never reached: callers clamp; the last guard
            raise ValueError("pwm %d out of range" % v)
        with open(os.path.join(self.fan_dir, "pwm1"), "w") as f:
            f.write(str(v))

    def read_rpm(self):
        try:
            return self._read_int(os.path.join(self.fan_dir, "fan1_input"))
        except (OSError, ValueError, TypeError):
            return None

    def scan_sensors(self):
        found = {}
        base = os.path.join(self.sysfs, "class/hwmon")
        try:
            entries = sorted(os.listdir(base))
        except OSError:
            entries = []
        for e in entries:
            d = os.path.join(base, e)
            try:
                with open(os.path.join(d, "name")) as f:
                    name = f.read().strip()
            except OSError:
                continue
            p = os.path.join(d, "temp1_input")
            if SENSOR_RE.match(name) and name not in found and self._sane(p):
                found[name] = p
        if len(found) < MIN_SENSORS:  # the same sensors as thermal zones
            base = os.path.join(self.sysfs, "class/thermal")
            try:
                entries = sorted(os.listdir(base))
            except OSError:
                entries = []
            for e in entries:
                if not e.startswith("thermal_zone"):
                    continue
                d = os.path.join(base, e)
                try:
                    with open(os.path.join(d, "type")) as f:
                        name = f.read().strip()
                except OSError:
                    continue
                p = os.path.join(d, "temp")
                if SENSOR_RE.match(name) and name not in found and self._sane(p):
                    found[name] = p
        self.sensors = sorted(found.items())
        self.fails = {n: 0 for n, _ in self.sensors}
        return len(self.sensors)

    def _sane(self, path):
        try:
            v = self._read_int(path) / 1000.0
        except (OSError, ValueError):
            return False
        return TEMP_SANE[0] < v < TEMP_SANE[1]

    def read_temps(self):
        """(hottest C, its name, number read) or raises RuntimeError when a sensor keeps failing."""
        best, best_name, n = None, "", 0
        for name, p in self.sensors:
            try:
                v = self._read_int(p) / 1000.0
                if not TEMP_SANE[0] < v < TEMP_SANE[1]:
                    raise ValueError("%.1f C" % v)
                self.fails[name] = 0
            except (OSError, ValueError) as e:
                self.fails[name] = self.fails.get(name, 0) + 1
                if self.fails[name] >= SENSOR_FAILS:
                    raise RuntimeError("temperature sensor %s cannot be read (%s)" % (name, e))
                continue
            n += 1
            if best is None or v > best:
                best, best_name = v, name
        if best is None or n < MIN_SENSORS - 1:
            raise RuntimeError("too few temperature sensors can be read (%d)" % n)
        return best, best_name, n


class Daemon:
    def __init__(self, args):
        self.args = args
        self.sd = Systemd(args.systemctl)
        self.hw = Hardware(args.sysfs)
        self.run_dir = args.run
        self.ctl = os.path.join(self.run_dir, "ctl")
        self.conf = self.load_conf(args.conf)
        self.state = "steam"          # steam | framefan | fallback
        self.reason = "starting"
        self.error = ""
        self.lockout = False          # after an error: wait for the switch to go off before trying again
        self.req_kind = "none"
        self.req_bytes = None
        self.req_initial = True       # a request already there when this started counts only once it changes
        self.req_change = None
        self.out_idle = None
        self.curve = None
        self.out = None
        self.last_write = -1e9
        self.last_decrease = -1e9
        self.readback_fails = 0
        self.stall_since = None
        self.valve_checked = -1e9
        self.valve_state = "unknown"
        self.valve_idle_checked = -1e9
        self.valve_bad_since = None
        self.fallback_retry = 0.0
        self.last_takeover = -1e9
        self.temp = None
        self.temp_name = ""
        self.temp_n = 0
        self.temp_read = -1e9
        self.charging = True          # until read: Valve's higher minimum
        self.charging_read = -1e9
        self.app_missing_since = None
        self.app_checked = -1e9
        self.removing = False
        self.stop = False

    # ------------------------------------------------------------- setup --
    @staticmethod
    def load_conf(path):
        conf = {}
        with open(path) as f:
            for line in f:
                k, _, v = line.strip().partition("=")
                if k:
                    conf[k] = v
        conf["uid"] = int(conf["uid"])
        if conf["uid"] < 1000:
            raise ValueError("uid in %s must be a normal user's" % path)
        return conf

    def prepare_ctl(self):
        os.makedirs(self.run_dir, mode=0o755, exist_ok=True)
        try:
            st = os.lstat(self.ctl)
            ok = stat.S_ISDIR(st.st_mode) and st.st_uid == self.conf["uid"]
        except FileNotFoundError:
            st, ok = None, False
        if st is not None and not ok:
            if stat.S_ISDIR(st.st_mode) and not stat.S_ISLNK(st.st_mode):
                for e in os.listdir(self.ctl):
                    os.unlink(os.path.join(self.ctl, e))
                os.rmdir(self.ctl)
            else:
                os.unlink(self.ctl)
        if not ok:
            os.mkdir(self.ctl, 0o700)
            os.chown(self.ctl, self.conf["uid"], -1)
            os.chmod(self.ctl, 0o700)

    # ----------------------------------------------------------- request --
    def read_request(self, now):
        path = os.path.join(self.ctl, "request")
        try:
            fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
        except FileNotFoundError:
            self.req_bytes = None
            self.req_initial = False
            return "none", None
        except OSError:
            return "invalid", None  # a symlink or something else that is not the window's file
        try:
            st = os.fstat(fd)
            if not stat.S_ISREG(st.st_mode) or st.st_uid != self.conf["uid"] or st.st_size > REQUEST_MAX:
                return "invalid", None
            data = os.read(fd, REQUEST_MAX + 1)
        finally:
            os.close(fd)
        if len(data) > REQUEST_MAX:
            return "invalid", None
        if data != self.req_bytes:
            if not self.req_initial:  # changed, or just written by the window
                self.req_change = now
            self.req_bytes = data
        self.req_initial = False
        parsed = parse_request(data)
        if parsed is None:
            return "invalid", None
        kind, curve, _seq = parsed
        if kind == "off":
            return "off", None
        if self.req_change is None or now - self.req_change > HEARTBEAT_S:
            return "stale", curve
        return "on", curve

    # ------------------------------------------------------------- fan ----
    def set_pwm(self, v, now):
        v = int(min(PWM_MAX, max(PWM_MIN, v)))
        if not self.hw.fan_ok():
            raise RuntimeError("the fan device disappeared")
        self.hw.write_pwm(v)
        self.last_write = now
        back = self.hw.read_pwm()
        if abs(back - v) > READBACK_TOLERANCE:
            self.readback_fails += 1
            if self.readback_fails >= READBACK_FAILS:
                raise RuntimeError("the fan does not keep its speed (wrote %d, reads %d)" % (v, back))
        else:
            self.readback_fails = 0
        self.out = v

    def read_temps(self, now):
        self.temp, self.temp_name, self.temp_n = self.hw.read_temps()
        self.temp_read = now
        if now - self.charging_read >= 2.0:
            # SteamOS's charger daemon. Valve's controller keeps the fan faster while plugged in; so does
            # FrameFan, also when the file cannot be read.
            self.charging_read = now
            try:
                with open(os.path.join(self.args.charger, "battery_status")) as f:
                    self.charging = f.read().strip() != "Discharging"
            except OSError:
                self.charging = True

    def valve_wait(self, want, seconds):
        end = time.monotonic() + seconds
        st = self.sd.state(VALVE_UNIT)
        while st not in want and time.monotonic() < end:
            self.sd.notify("WATCHDOG=1")
            time.sleep(0.2)
            st = self.sd.state(VALVE_UNIT)
        self.valve_state = st
        return st in want

    # -------------------------------------------------------- take over --
    def take_over(self, curve, now):
        self.last_takeover = now
        if not self.sd.loaded(VALVE_UNIT):
            return self.refuse("SteamOS's fan service %s was not found" % VALVE_UNIT)
        if not self.hw.find_fan():
            return self.refuse("the fan (%s) was not found%s" % (
                FAN_HWMON, "" if self.hw.fan_count == 0 else ", or found %d times" % self.hw.fan_count))
        try:
            p0 = self.hw.read_pwm()
        except (OSError, ValueError) as e:
            return self.refuse("the fan's speed cannot be read (%s)" % e)
        if self.hw.scan_sensors() < MIN_SENSORS:
            return self.refuse("only %d CPU/GPU temperature sensors were found" % len(self.hw.sensors))
        if not any(n.startswith("gpu") for n, _ in self.hw.sensors):
            return self.refuse("no GPU temperature sensor was found")
        rc, deps = self.sd.run("show", "-p", "RequiredBy", "-p", "BoundBy", "--value", VALVE_UNIT)
        if rc != 0 or deps.strip():
            # Stopping it would stop these too, and starting it again would not bring them back.
            return self.refuse("other services depend on %s (%s)" % (VALVE_UNIT, deps.strip() or "systemctl failed"))
        try:
            self.read_temps(now)
        except RuntimeError as e:
            return self.refuse(str(e))
        log("taking the fan: %.1f C (%s), Valve's PWM %d" % (self.temp, self.temp_name, p0))
        # From here on hand_back() must start Valve's service again, whatever happens.
        self.state = "framefan"
        self.out = None
        self.sd.run("stop", VALVE_UNIT)
        if not self.valve_wait(("inactive", "failed"), 5.0):
            return self.hand_back("SteamOS's fan service did not stop (%s)" % self.valve_state, error=True)
        self.reason = ""
        self.error = ""
        self.curve = curve
        self.readback_fails = 0
        self.stall_since = None
        self.valve_checked = time.monotonic()
        try:
            # Start where Valve was running it, then move to the curve smoothly (at once when hot).
            start = min(PWM_MAX, max(PWM_MIN, p0))
            if self.temp >= RAMP_FREE_C:
                start = max(start, target_pwm(curve, self.temp, self.charging))
            self.set_pwm(start, now)
        except (OSError, ValueError, RuntimeError) as e:
            return self.hand_back("the fan's speed cannot be set (%s)" % e, error=True, full=True)
        self.last_decrease = now

    def refuse(self, why):
        log("not taking the fan: " + why)
        self.error = why
        self.reason = "error"
        self.lockout = True

    # ------------------------------------------------------- hand back ----
    def hand_back(self, why, error=False, full=False):
        """Valve's controller gets the fan back. `full`: full speed first (we lost track of something)."""
        if self.state == "steam":
            return
        log("handing the fan back to SteamOS: " + why)
        if full:
            try:
                if self.hw.fan_ok():
                    self.hw.write_pwm(PWM_MAX)
                    self.out = PWM_MAX
            except (OSError, ValueError) as e:
                log("full speed write failed: %s" % e)
        self.sd.run("start", VALVE_UNIT)
        if self.valve_wait(("active",), 5.0):
            self.state = "steam"
            self.out = None
        else:
            self.state = "fallback"
            self.fallback_retry = time.monotonic() + FALLBACK_RETRY_S
            why += "; SteamOS's fan service did not start (%s), FrameFan keeps the fan on its safety floor" \
                   " and tries again" % self.valve_state
            error = True
        self.reason = why if not error else "error"
        if error:
            self.error = why
            self.lockout = True
        else:
            self.error = ""

    # ------------------------------------------------------------ ticks ---
    def tick(self):
        now = time.monotonic()
        kind, curve = self.read_request(now)
        self.req_kind = kind
        if kind in ("none", "off") and self.lockout:
            self.lockout = False  # the switch went off (or the window closed): a new "on" may try again
            self.error = ""

        if self.state == "framefan":
            self.tick_framefan(kind, curve, now)
        elif self.state == "fallback":
            self.tick_fallback(now)
        else:
            if now - self.temp_read >= 1.0:
                self.idle_readings(now)
            if kind == "on" and not self.lockout and not self.removing and now - self.last_takeover >= TAKEOVER_GAP_S:
                self.take_over(curve, now)
            elif self.lockout:
                self.reason = "error"
            else:
                self.reason = {"none": "the FrameFan window is closed", "off": "fan control is off",
                               "stale": "the FrameFan window stopped answering",
                               "invalid": "the request is not valid", "on": "starting"}[kind]
            if self.state == "steam":
                self.watch_valve(now)
            if self.state == "steam" and not self.removing:
                self.check_app(now)

    def tick_framefan(self, kind, curve, now):
        if kind != "on":
            why = {"none": "the FrameFan window was closed", "off": "fan control was turned off",
                   "stale": "the FrameFan window stopped answering",
                   "invalid": "the request is not valid"}[kind]
            return self.hand_back(why, error=(kind == "invalid"))
        self.curve = curve
        if now - self.valve_checked >= VALVE_CHECK_S:
            self.valve_checked = now
            self.valve_state = self.sd.state(VALVE_UNIT)
            if self.valve_state not in ("inactive", "failed", "active", "activating", "reloading"):
                # systemctl did not give a clear answer: make sure Valve's service runs.
                return self.hand_back("SteamOS's fan service is in an unknown state (%s)" % self.valve_state,
                                      error=True, full=True)
            if self.valve_state not in ("inactive", "failed"):
                # Something started Valve's service again: it wins, FrameFan does not fight it.
                log("SteamOS's fan service is %s again: it has the fan" % self.valve_state)
                self.state = "steam"
                self.out = None
                self.valve_bad_since = now  # it must reach "active" in VALVE_BAD_S, or FrameFan takes care again
                self.valve_idle_checked = -1e9
                self.reason = "error"
                self.error = "SteamOS started its fan service again and took the fan back"
                self.lockout = True
                return
        try:
            self.read_temps(now)
            t = target_pwm(self.curve, self.temp, self.charging)
            v = self.out if self.out is not None else t
            if t >= v:
                v = t if (self.temp >= RAMP_FREE_C or t - v <= RAMP_UP_STEP) else v + RAMP_UP_STEP
                self.last_decrease = now
            elif now - self.last_decrease >= DECREASE_EVERY_S:
                v -= 1
                self.last_decrease = now
            if v != self.out or now - self.last_write >= REASSERT_S:
                self.set_pwm(v, now)
            rpm = self.hw.read_rpm()
            if rpm == 0 and self.out >= 45:
                self.stall_since = self.stall_since if self.stall_since is not None else now
                if now - self.stall_since >= STALL_S:
                    raise RuntimeError("the fan does not seem to turn (0 rpm at PWM %d)" % self.out)
            else:
                self.stall_since = None
        except (OSError, ValueError, RuntimeError) as e:
            self.hand_back(str(e), error=True, full=True)

    def watch_valve(self, now):
        """While SteamOS has the fan its service must run; started again if not, FrameFan's floor if it never does."""
        if now - self.valve_idle_checked < VALVE_IDLE_CHECK_S:
            return
        self.valve_idle_checked = now
        self.valve_state = self.sd.state(VALVE_UNIT)
        if self.valve_state == "active":
            self.valve_bad_since = None
            return
        if self.valve_bad_since is None:
            self.valve_bad_since = now
        if self.valve_state not in ("activating", "reloading"):
            log("SteamOS's fan service is %s: starting it" % self.valve_state)
            self.sd.run("start", VALVE_UNIT)
        if now - self.valve_bad_since >= VALVE_BAD_S:
            log("SteamOS's fan service does not run: FrameFan keeps the fan on its safety floor")
            self.hw.find_fan()
            if not self.hw.sensors:
                self.hw.scan_sensors()
            self.state = "fallback"
            self.out = None
            self.reason = "error"
            self.error = "SteamOS's fan service does not run (%s); FrameFan keeps the fan on its safety floor" \
                         " and tries again" % self.valve_state
            self.lockout = True
            self.fallback_retry = now + FALLBACK_RETRY_S
            self.valve_bad_since = None

    def tick_fallback(self, now):
        """Valve's service did not come back: keep the fan safe ourselves and keep asking."""
        try:
            self.read_temps(now)
            v = target_pwm(FLOOR, self.temp, self.charging)
        except RuntimeError:
            v = PWM_MAX
        try:
            if self.hw.fan_ok() and (v != self.out or now - self.last_write >= REASSERT_S):
                self.hw.write_pwm(v)
                self.out = v
                self.last_write = now
        except (OSError, ValueError) as e:
            log("fallback write failed: %s" % e)
        if now >= self.fallback_retry:
            self.fallback_retry = now + FALLBACK_RETRY_S
            self.sd.run("start", VALVE_UNIT)
            if self.valve_wait(("active",), 5.0):
                log("SteamOS's fan service is running again")
                self.state = "steam"
                self.out = None
                self.valve_bad_since = None

    def idle_readings(self, now):
        """For the window's display only, while Valve has the fan."""
        self.temp_read = now
        try:
            if not self.hw.sensors or now - self.hw.scanned >= 30:
                self.hw.scan_sensors()
                self.hw.scanned = now
            self.temp, self.temp_name, self.temp_n = self.hw.read_temps()
        except RuntimeError:
            self.temp, self.temp_name, self.temp_n = None, "", 0
            self.hw.scanned = -1e9
        if not self.hw.fan_ok():
            self.hw.find_fan()
        try:
            self.out_idle = self.hw.read_pwm() if self.hw.fan_dir else None
        except (OSError, ValueError):
            self.out_idle = None

    def check_app(self, now):
        """FrameFan uninstalled (its program gone for a minute): remove this service too."""
        if now - self.app_checked < 10:
            return
        self.app_checked = now
        home, app = self.conf.get("home", ""), self.conf.get("app", "")
        if not home or not app or not os.path.isdir(home) or os.path.exists(os.path.join(app, "framefan")):
            self.app_missing_since = None
            return
        if self.app_missing_since is None:
            self.app_missing_since = now
            return
        if now - self.app_missing_since >= UNINSTALL_AFTER_S and not self.args.no_self_remove:
            log("FrameFan was uninstalled: removing its fan service")
            self.removing = True
            script = os.path.join(os.path.dirname(os.path.abspath(self.args.conf)), "uninstall-root.sh")
            subprocess.run(["systemd-run", "--no-block", "--collect", "--quiet", "--unit=framefan-remove",
                            "/bin/bash", script, "--self"], timeout=SYSTEMCTL_TIMEOUT,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    # ----------------------------------------------------------- status ---
    def write_status(self):
        rpm = self.hw.read_rpm() if self.hw.fan_dir else None
        pwm = self.out if self.state != "steam" else getattr(self, "out_idle", None)
        st = {
            "daemon": VERSION, "protocol": PROTOCOL, "updated": time.time(),
            "state": self.state, "reason": self.reason, "error": self.error, "lockout": self.lockout,
            "request": self.req_kind,
            "temp_c": None if self.temp is None else round(self.temp, 1),
            "sensor": self.temp_name, "sensors": self.temp_n,
            "pwm": pwm, "pwm_max": PWM_MAX, "rpm": rpm,
            "fan_found": bool(self.hw.fan_dir),
            "charging": self.charging,
            "valve": self.valve_state,
            "floor": [list(p) for p in FLOOR],
            "curve": [list(p) for p in self.curve] if (self.curve and self.state == "framefan") else None,
        }
        tmp = os.path.join(self.run_dir, "status.json.tmp")
        with open(tmp, "w") as f:
            json.dump(st, f)
        os.chmod(tmp, 0o644)
        os.replace(tmp, os.path.join(self.run_dir, "status.json"))

    def run(self):
        self.prepare_ctl()
        # Whatever happened before this start (a crash, a reboot): Valve's controller has the fan.
        self.sd.run("start", VALVE_UNIT)
        self.valve_state = self.sd.state(VALVE_UNIT)
        self.hw.find_fan()
        self.reason = "the FrameFan window is closed"
        self.sd.notify("READY=1")
        log("framefand %s: SteamOS has the fan (%s)" % (VERSION, self.valve_state))
        while not self.stop:
            try:
                self.tick()
            except Exception as e:  # anything unexpected: Valve gets the fan, full speed in between
                log("internal error: %r" % (e,))
                try:
                    self.hand_back("internal error: %s" % e, error=True, full=True)
                except Exception as e2:
                    log("hand back failed: %r" % (e2,))
                    os._exit(1)  # systemd: ExecStopPost starts Valve's service, then restarts us
            try:
                self.write_status()
            except OSError as e:
                log("status: %s" % e)
            self.sd.notify("WATCHDOG=1")
            time.sleep(self.args.tick)
        stopping = self.state != "steam" and self.sd.run("is-system-running")[1].strip() == "stopping"
        if stopping:
            # The headset is shutting down: SteamOS's service cannot be started now and is not needed.
            # Leave the fan as SteamOS's controller itself does when it stops (faster only if still hot).
            try:
                t, _, _ = self.hw.read_temps()
            except RuntimeError:
                t = None
            v = PWM_MAX if t is None else max(VALVE_STOP_PWM, target_pwm(FLOOR, t, self.charging))
            try:
                if self.hw.fan_ok():
                    self.hw.write_pwm(v)
                    log("shutting down: leaving the fan at PWM %d, as SteamOS's controller does" % v)
            except (OSError, ValueError) as e:
                log("shutdown write failed: %s" % e)
        else:
            self.hand_back("FrameFan's fan service stopped")
        if self.state != "steam" and not stopping:
            # SteamOS's service did not start: nobody will set the fan after this process; full speed.
            try:
                if self.hw.fan_ok():
                    self.hw.write_pwm(PWM_MAX)
                    log("leaving the fan at full speed: SteamOS's fan service is not running")
            except (OSError, ValueError) as e:
                log("full speed write failed: %s" % e)
        try:
            self.write_status()
        except OSError:
            pass


def selftest():
    assert target_pwm(FLOOR, 20) == PWM_MIN and target_pwm(FLOOR, 99) == PWM_MAX
    assert target_pwm([(20, 30), (100, 30)], 78) == 78
    assert parse_curve("40:30 50:35") == [(40, 30), (50, 35)]
    assert parse_curve("40:30 41:35") is None and parse_curve("40:99 50:99") is None
    assert parse_request(b"framefan 1\nseq 1\non 0\n")[0] == "off"
    assert parse_request(b"framefan 1\nseq 1\non 1\ncurve 40:30 80:90\n")[0] == "on"
    assert parse_request(b"framefan 1\nseq 1\non 1\ncurve 40:20 80:90\n") is None
    print(json.dumps({"ok": True, "version": VERSION, "python": sys.version.split()[0]}))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--sysfs", default="/sys")
    ap.add_argument("--run", default="/run/framefan")
    ap.add_argument("--conf", default="/etc/framefan/framefan.conf")
    ap.add_argument("--systemctl", default="/usr/bin/systemctl")
    ap.add_argument("--charger", default="/run/deckardcharger")
    ap.add_argument("--tick", type=float, default=0.25)
    ap.add_argument("--no-self-remove", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    d = Daemon(args)

    def on_signal(*_):
        d.stop = True
    for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(s, on_signal)
    d.run()


if __name__ == "__main__":
    main()
