"""Tests of FrameFan's root fan service (root/framefand.py) against a fake sysfs and a fake systemctl.

Every way FrameFan can lose track of the fan must end with SteamOS's controller running it again.
Runs in-process with short timings:  python3 tests/test_framefand.py   (as root: it chowns files)
"""
import json
import os
import shutil
import stat
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "root"))
import framefand as fd  # noqa: E402

UID = 4242  # the window's user (files are chowned to it; tests run as root)

FAKE_SYSTEMCTL = r'''#!/usr/bin/env python3
import json, os, sys
db = os.environ.get("FAKE_DB") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "units.json")
s = json.load(open(db))
a = sys.argv[1:]
open(db + ".log", "a").write(" ".join(a) + "\n")
def save(): json.dump(s, open(db + ".tmp", "w")); os.replace(db + ".tmp", db)
u = a[-1]
if a[0] == "is-active":
    st = s["units"].get(u, "inactive") if not s.get("hang") else "unknown"
    print(st); sys.exit(0 if st == "active" else 3)
if a[0] == "is-system-running":
    print(s.get("system", "running")); sys.exit(0 if s.get("system", "running") == "running" else 1)
if a[0] == "show":
    if "LoadState" in a: print("loaded" if u in s["units"] else "not-found")
    else: print(s.get("deps", ""))
    sys.exit(0)
if a[0] == "start":
    if s.get("fail_start"): sys.exit(1)
    s["units"][u] = "active"
    if s.get("on_start_pwm") is not None: open(s["pwm_path"], "w").write(str(s["on_start_pwm"]))
    save(); sys.exit(0)
if a[0] == "stop":
    if s.get("fail_stop"): sys.exit(1)
    s["units"][u] = "inactive"; save(); sys.exit(0)
sys.exit(1)
'''


class Rig:
    def __init__(self, sensors=13, temp=50.0):
        self.dir = tempfile.mkdtemp(prefix="framefand-test-")
        self.sys = os.path.join(self.dir, "sys")
        self.run = os.path.join(self.dir, "run")
        self.home = os.path.join(self.dir, "home")
        os.makedirs(os.path.join(self.home, ".local/share/framefan/app"))
        open(os.path.join(self.home, ".local/share/framefan/app/framefan"), "w").close()
        hw = os.path.join(self.sys, "class/hwmon")
        os.makedirs(hw)
        self.fan = os.path.join(hw, "hwmon3")
        os.makedirs(self.fan)
        self.w(os.path.join(self.fan, "name"), "slg4ax46073v")
        self.w(os.path.join(self.fan, "pwm1"), "40")
        self.w(os.path.join(self.fan, "fan1_input"), "3000")
        self.w(os.path.join(self.fan, "pwm1_enable"), "1")
        names = ["cpu7_middle_thermal", "cpu0_thermal", "cpu1_thermal"] + \
                ["cpu%d_bottom_thermal" % i for i in range(2, 7)] + ["gpuss_%d_thermal" % i for i in range(5)]
        self.sensor_files = []
        for i, n in enumerate(names[:sensors]):
            d = os.path.join(hw, "hwmon%d" % (10 + i))
            os.makedirs(d)
            self.w(os.path.join(d, "name"), n)
            self.sensor_files.append(os.path.join(d, "temp1_input"))
        d = os.path.join(hw, "hwmon40")  # something that is not a CPU/GPU sensor
        os.makedirs(d)
        self.w(os.path.join(d, "name"), "battery")
        self.w(os.path.join(d, "temp1_input"), "99000")
        self.set_temp(temp)
        self.conf = os.path.join(self.dir, "framefan.conf")
        self.w(self.conf, "user=test\nuid=%d\nhome=%s\napp=%s/.local/share/framefan/app\n" % (UID, self.home, self.home))
        self.w(os.path.join(self.dir, "uninstall-root.sh"), "#!/bin/sh\n")
        self.systemctl = os.path.join(self.dir, "systemctl")
        self.w(self.systemctl, FAKE_SYSTEMCTL)
        os.chmod(self.systemctl, 0o755)
        self.db = os.path.join(self.dir, "units.json")
        self.set_db(units={fd.VALVE_UNIT: "active"}, pwm_path=os.path.join(self.fan, "pwm1"), on_start_pwm=None)
        self.charger = os.path.join(self.dir, "deckardcharger")
        os.makedirs(self.charger)
        self.w(os.path.join(self.charger, "battery_status"), "Discharging")
        self.seq = 0
        self.d = None
        self.thread = None

    @staticmethod
    def w(p, t):
        with open(p, "w") as f:
            f.write(t)

    def set_temp(self, c, which=None):
        for i, p in enumerate(self.sensor_files):
            v = c if (which is None or i == which) else 40.0
            if which is None or i == which:
                self.w(p, str(int(c * 1000)))
            elif not os.path.exists(p):
                self.w(p, str(int(v * 1000)))

    def set_db(self, **kv):
        s = json.load(open(self.db)) if os.path.exists(self.db) else {}
        s.update(kv)
        with open(self.db + ".set", "w") as f:
            json.dump(s, f)
        os.replace(self.db + ".set", self.db)  # the fake systemctl may be reading it

    def valve(self):
        return json.load(open(self.db))["units"].get(fd.VALVE_UNIT)

    def calls(self):
        try:
            return open(self.db + ".log").read().split("\n")
        except FileNotFoundError:
            return []

    def pwm(self):
        # The fake pwm1 is a plain file: a read can land between the daemon's truncate and write
        # (real sysfs attributes are written in one step).
        for _ in range(50):
            try:
                return int(open(os.path.join(self.fan, "pwm1")).read())
            except ValueError:
                time.sleep(0.005)
        raise AssertionError("pwm1 unreadable")

    def request(self, on=True, curve="40:30 50:35 60:45 70:60 80:80 90:98", raw=None):
        self.seq += 1
        text = raw if raw is not None else "framefan 1\nseq %d\non %d\n%s" % (
            self.seq, 1 if on else 0, ("curve %s\n" % curve) if on else "")
        ctl = os.path.join(self.run, "ctl")
        tmp = os.path.join(ctl, ".request.tmp")
        self.w(tmp, text)
        os.chown(tmp, UID, UID)
        os.replace(tmp, os.path.join(ctl, "request"))

    def drop_request(self):
        try:
            os.unlink(os.path.join(self.run, "ctl", "request"))
        except FileNotFoundError:
            pass

    def start(self):
        class A:
            pass
        a = A()
        a.sysfs, a.run, a.conf, a.systemctl, a.tick, a.no_self_remove = self.sys, self.run, self.conf, self.systemctl, 0.02, False
        a.charger = self.charger
        self.d = fd.Daemon(a)
        self.thread = threading.Thread(target=self.d.run, daemon=True)
        self.thread.start()
        self.wait(lambda: os.path.exists(os.path.join(self.run, "status.json")))
        return self.d

    def status(self):
        return json.load(open(os.path.join(self.run, "status.json")))

    def stop(self):
        if self.d:
            self.d.stop = True
            self.thread.join(10)

    @staticmethod
    def wait(cond, timeout=5.0):
        end = time.time() + timeout
        while time.time() < end:
            if cond():
                return True
            time.sleep(0.02)
        return cond()

    def heartbeat_for(self, seconds, **kw):
        end = time.time() + seconds
        while time.time() < end:
            self.request(**kw)
            time.sleep(0.1)

    def take(self, **kw):
        """Window opens and asks; returns once FrameFan has the fan."""
        self.request(**kw)
        ok = self.wait(lambda: (self.request(**kw), self.status()["state"] == "framefan")[1], 5)
        assert ok, self.status()

    def close(self):
        self.stop()
        shutil.rmtree(self.dir, ignore_errors=True)


class FastTimings(unittest.TestCase):
    saved = {}

    def setUp(self):
        for k, v in dict(HEARTBEAT_S=0.6, DECREASE_EVERY_S=0.02, STALL_S=0.4, VALVE_CHECK_S=0.05, TAKEOVER_GAP_S=0.1,
                         UNINSTALL_AFTER_S=0.3, FALLBACK_RETRY_S=0.3, REASSERT_S=0.3, VALVE_IDLE_CHECK_S=0.05,
                         VALVE_BAD_S=0.4).items():
            self.saved[k] = getattr(fd, k)
            setattr(fd, k, v)
        self.r = Rig()

    def tearDown(self):
        self.r.close()
        for k, v in self.saved.items():
            setattr(fd, k, v)


class Pure(unittest.TestCase):
    def test_floor_always_wins(self):
        low = [(20, 30), (100, 30)]
        for t in range(0, 120):
            self.assertGreaterEqual(fd.target_pwm(low, t), fd.floor_pwm(t) - 1e-9)
            self.assertLessEqual(fd.target_pwm([(20, 98), (90, 98)], t), fd.PWM_MAX)
            self.assertGreaterEqual(fd.target_pwm(low, t), fd.PWM_MIN)
        self.assertGreaterEqual(fd.target_pwm(low, 72), 55)  # Valve's highest speed from 72 C
        self.assertGreaterEqual(fd.target_pwm(low, 78), 78)
        self.assertEqual(fd.target_pwm(low, 85), 98)
        self.assertEqual(fd.target_pwm(low, 130), 98)
        self.assertEqual(fd.target_pwm(low, 40, charging=True), 40)

    def test_curves(self):
        self.assertIsNone(fd.parse_curve("40:30"))                       # one point
        self.assertIsNone(fd.parse_curve(" ".join("%d:40" % (20 + 3 * i) for i in range(9))))  # nine
        self.assertIsNone(fd.parse_curve("40:29 60:40"))                 # stops the fan
        self.assertIsNone(fd.parse_curve("40:30 60:99"))                 # over 98
        self.assertIsNone(fd.parse_curve("40:50 60:40"))                 # slows down when hotter
        self.assertIsNone(fd.parse_curve("60:40 40:50"))                 # not in order
        self.assertIsNone(fd.parse_curve("40:30 41:40"))                 # closer than 2 C
        self.assertIsNone(fd.parse_curve("19:30 60:40"))
        self.assertIsNone(fd.parse_curve("40:30 60:40x"))
        self.assertIsNone(fd.parse_curve("40:30 -60:40"))
        self.assertEqual(fd.parse_curve("40:30 60:40"), [(40, 30), (60, 40)])

    def test_requests(self):
        ok = b"framefan 1\nseq 3\non 1\ncurve 40:30 60:40\n"
        self.assertEqual(fd.parse_request(ok)[0], "on")
        self.assertEqual(fd.parse_request(b"framefan 1\nseq 3\non 0\n")[0], "off")
        for bad in (b"", b"framefan 2\nseq 1\non 0\n", b"framefan 1\non 1\ncurve 40:30 60:40\n",
                    b"framefan 1\nseq 1\non 1\n", b"framefan 1\nseq 1\non 2\n",
                    b"framefan 1\nseq 1\non 0\nevil 1\n", b"framefan 1\nseq 1\non 0\non 1\n",
                    b"framefan 1\nseq 1\non 1\ncurve 40:30 60:40\xff\n"):
            self.assertIsNone(fd.parse_request(bad), bad)


class Daemon(FastTimings):
    def test_start_gives_valve_the_fan_and_never_stops_it_unasked(self):
        r = self.r
        r.set_db(units={fd.VALVE_UNIT: "inactive"})  # e.g. left stopped by a crash
        r.start()
        self.assertTrue(r.wait(lambda: r.valve() == "active"))
        time.sleep(0.3)
        self.assertEqual(r.status()["state"], "steam")
        self.assertNotIn("stop " + fd.VALVE_UNIT, r.calls())
        st = os.stat(os.path.join(r.run, "ctl"))
        self.assertEqual((st.st_uid, stat.S_IMODE(st.st_mode)), (UID, 0o700))
        self.assertEqual(r.status()["temp_c"], 50.0)

    def test_takes_the_fan_follows_the_curve_and_floor(self):
        r = self.r
        r.start()
        r.take()
        self.assertEqual(r.valve(), "inactive")
        r.set_temp(80.0)
        r.heartbeat_for(0.3)
        self.assertEqual(r.pwm(), fd.target_pwm(fd.parse_curve("40:30 50:35 60:45 70:60 80:80 90:98"), 80))
        # A curve below the floor: the floor wins.
        r.heartbeat_for(1.0, curve="40:30 95:30")
        self.assertEqual(r.pwm(), fd.target_pwm(fd.FLOOR, 80.0))
        self.assertGreaterEqual(r.pwm(), 78)
        r.set_temp(90.0)
        r.heartbeat_for(0.3, curve="40:30 95:30")
        self.assertEqual(r.pwm(), 98)

    def test_switch_off_hands_back_at_once(self):
        r = self.r
        r.start()
        r.take()
        t0 = time.time()
        r.request(on=False)
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        self.assertLess(time.time() - t0, 1.0)
        self.assertTrue(r.wait(lambda: r.status()["state"] == "steam", 1))

    def test_window_closed_or_hung_hands_back(self):
        r = self.r
        r.start()
        r.take()
        r.drop_request()  # closed
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        r.take()
        # hung: the file stays but stops changing
        self.assertTrue(r.wait(lambda: r.valve() == "active", 3))
        self.assertTrue(r.wait(lambda: r.status()["request"] == "stale", 1))

    def test_old_request_from_before_a_restart_is_not_obeyed(self):
        r = self.r
        os.makedirs(os.path.join(r.run, "ctl"))
        os.chown(os.path.join(r.run, "ctl"), UID, UID)
        os.chmod(os.path.join(r.run, "ctl"), 0o700)
        r.request()
        r.start()
        time.sleep(0.8)
        self.assertEqual(r.valve(), "active")
        self.assertNotIn("stop " + fd.VALVE_UNIT, r.calls())

    def test_bad_requests_are_refused(self):
        r = self.r
        r.start()
        ctl = os.path.join(r.run, "ctl")
        r.heartbeat_for(0.5)  # the window's own requests take the fan ...
        self.assertEqual(r.status()["state"], "framefan")
        # ... one owned by someone else hands it back
        os.unlink(os.path.join(ctl, "request"))
        r.w(os.path.join(ctl, "request"), "framefan 1\nseq 99\non 1\ncurve 40:30 60:40\n")  # owned by root
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        self.assertTrue(r.wait(lambda: r.status()["lockout"], 1))
        # a symlink
        os.unlink(os.path.join(ctl, "request"))
        os.symlink("/etc/passwd", os.path.join(ctl, "request"))
        time.sleep(0.2)
        self.assertEqual(r.status()["request"], "invalid")
        os.unlink(os.path.join(ctl, "request"))
        # a FIFO does not block it
        os.mkfifo(os.path.join(ctl, "request"))
        time.sleep(0.2)
        self.assertEqual(r.status()["request"], "invalid")
        os.unlink(os.path.join(ctl, "request"))
        # unsafe curve
        r.heartbeat_for(0.5, curve="40:20 60:40")
        self.assertEqual(r.valve(), "active")
        self.assertEqual(r.status()["state"], "steam")

    def test_error_locks_out_until_switched_off(self):
        r = self.r
        r.start()
        r.take()
        r.w(r.sensor_files[0], "garbage")
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        self.assertTrue(r.wait(lambda: r.status()["state"] == "steam", 1))
        self.assertIn("cpu", r.status()["error"])
        r.w(r.sensor_files[0], "50000")
        r.heartbeat_for(0.6)
        self.assertEqual(r.status()["state"], "steam")  # no flapping while the switch stays on
        r.request(on=False)
        time.sleep(0.1)
        r.take()  # off and on again: tries again

    def test_sensor_failure_goes_full_speed_then_valve(self):
        r = self.r
        r.set_db(on_start_pwm=35)  # Valve's start step writes its own value afterwards
        r.start()
        r.take()
        os.unlink(r.sensor_files[3])
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        self.assertIn("start " + fd.VALVE_UNIT, r.calls())

    def test_too_few_sensors_never_takes_the_fan(self):
        r = self.r
        r.close()
        self.r = r = Rig(sensors=3)
        r.start()
        r.heartbeat_for(0.6)
        self.assertEqual(r.status()["state"], "steam")
        self.assertIn("sensors", r.status()["error"])
        self.assertNotIn("stop " + fd.VALVE_UNIT, r.calls())

    def test_insane_temperature_counts_as_a_failure(self):
        r = self.r
        r.start()
        r.take()
        r.set_temp(200.0, which=2)
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))

    def test_no_fan_never_takes(self):
        r = self.r
        r.w(os.path.join(r.fan, "name"), "something")
        r.start()
        r.heartbeat_for(0.6)
        self.assertEqual(r.status()["state"], "steam")
        self.assertIn("fan", r.status()["error"])
        self.assertNotIn("stop " + fd.VALVE_UNIT, r.calls())

    def test_valve_started_by_someone_else_wins(self):
        r = self.r
        r.start()
        r.take()
        r.set_db(units={fd.VALVE_UNIT: "active"})
        self.assertTrue(r.wait(lambda: r.status()["state"] == "steam", 2))
        n = r.pwm()
        r.heartbeat_for(0.5)
        self.assertEqual(r.status()["state"], "steam")  # does not fight it
        self.assertEqual(r.pwm(), n)

    def test_systemctl_unclear_answer_hands_back(self):
        r = self.r
        r.start()
        r.take()
        r.set_db(hang=True)
        r.heartbeat_for(0.3)
        r.set_db(hang=False)
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        self.assertIn("start " + fd.VALVE_UNIT, r.calls())

    def test_valve_does_not_stop(self):
        r = self.r
        r.set_db(fail_stop=True)
        r.start()
        r.heartbeat_for(0.8)
        self.assertEqual(r.valve(), "active")
        self.assertEqual(r.status()["state"], "steam")

    def test_valve_does_not_start_again_fallback_keeps_it_safe(self):
        r = self.r
        r.start()
        r.take()
        r.set_db(fail_start=True)
        r.set_temp(84.0)
        r.request(on=False)
        self.assertTrue(r.wait(lambda: r.status()["state"] == "fallback", 8))
        self.assertTrue(r.wait(lambda: r.pwm() >= fd.target_pwm(fd.FLOOR, 84.0), 2))
        r.set_db(fail_start=False)
        self.assertTrue(r.wait(lambda: r.valve() == "active", 8))
        self.assertTrue(r.wait(lambda: r.status()["state"] == "steam", 2))

    def test_readback_mismatch_hands_back(self):
        r = self.r
        r.start()
        r.take()
        pwm = os.path.join(r.fan, "pwm1")
        os.unlink(pwm)
        os.mkfifo(pwm)  # writes go nowhere a read can see ... use a directory instead
        os.unlink(pwm)
        os.mkdir(pwm)
        self.assertTrue(r.wait(lambda: r.valve() == "active", 3))

    def test_stalled_fan_hands_back(self):
        r = self.r
        r.start()
        r.take()
        r.set_temp(80.0)
        r.w(os.path.join(r.fan, "fan1_input"), "0")
        r.heartbeat_for(1.0)
        self.assertEqual(r.valve(), "active")
        self.assertIn("turn", r.status()["error"])

    def test_slows_down_gently_speeds_up_at_once(self):
        r = self.r
        fd.DECREASE_EVERY_S = 0.2
        r.start()
        r.set_temp(85.0)
        r.take()
        r.heartbeat_for(0.2)
        hot = r.pwm()
        r.set_temp(40.0)
        r.heartbeat_for(0.5)
        self.assertGreater(r.pwm(), 40)
        self.assertLess(r.pwm(), hot)
        r.set_temp(88.0)
        r.heartbeat_for(0.15)
        self.assertEqual(r.pwm(), 98)

    def test_charging_keeps_valves_higher_minimum(self):
        r = self.r
        r.start()
        r.take(curve="40:30 95:30")
        r.heartbeat_for(1.0, curve="40:30 95:30")
        self.assertEqual(r.pwm(), 30)  # unplugged: Valve's own minimum
        r.w(os.path.join(r.charger, "battery_status"), "Charging")
        r.d.charging_read = -1e9
        r.heartbeat_for(0.3, curve="40:30 95:30")
        self.assertEqual(r.pwm(), 40)
        os.unlink(os.path.join(r.charger, "battery_status"))  # unknown: the same as charging
        r.d.charging_read = -1e9
        r.heartbeat_for(0.3, curve="40:30 95:30")
        self.assertEqual(r.pwm(), 40)

    def test_no_gpu_sensor_never_takes(self):
        r = self.r
        r.close()
        self.r = r = Rig(sensors=8)  # CPU sensors only
        r.start()
        r.heartbeat_for(0.6)
        self.assertEqual(r.status()["state"], "steam")
        self.assertIn("GPU", r.status()["error"])
        self.assertNotIn("stop " + fd.VALVE_UNIT, r.calls())

    def test_services_that_depend_on_valves_block_taking_the_fan(self):
        r = self.r
        r.set_db(deps="something-important.service")
        r.start()
        r.heartbeat_for(0.6)
        self.assertEqual(r.status()["state"], "steam")
        self.assertIn("depend", r.status()["error"])
        self.assertNotIn("stop " + fd.VALVE_UNIT, r.calls())

    def test_valve_stopped_while_it_has_the_fan_is_started_or_covered(self):
        r = self.r
        r.start()
        r.set_db(units={fd.VALVE_UNIT: "inactive"})  # someone stops it
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))  # started again
        r.set_db(units={fd.VALVE_UNIT: "failed"}, fail_start=True)  # and now it will not start
        r.set_temp(84.0)
        self.assertTrue(r.wait(lambda: r.status()["state"] == "fallback", 4))
        self.assertTrue(r.wait(lambda: r.pwm() >= fd.target_pwm(fd.FLOOR, 84.0), 2))
        r.set_db(fail_start=False)
        self.assertTrue(r.wait(lambda: r.status()["state"] == "steam", 4))

    def test_yielding_to_a_valve_that_never_comes_up(self):
        r = self.r
        r.start()
        r.take()
        r.set_db(units={fd.VALVE_UNIT: "activating"}, fail_start=True)
        self.assertTrue(r.wait(lambda: r.status()["state"] == "fallback", 4))

    def test_exit_without_a_controller_leaves_full_speed(self):
        r = self.r
        r.start()
        r.take()
        r.set_db(fail_start=True)
        r.stop()
        self.assertEqual(r.pwm(), 98)

    def test_speeds_up_smoothly_when_not_hot(self):
        r = self.r
        r.start()
        r.set_temp(60.0)
        r.take(curve="40:98 95:98")  # full speed wanted, from Valve's 40
        first = r.pwm()
        self.assertLess(first, 98)
        self.assertTrue(r.wait(lambda: (r.request(curve="40:98 95:98"), r.pwm() == 98)[1], 3))

    def test_shutdown_leaves_valves_stop_speed_not_full(self):
        r = self.r
        r.start()
        r.set_temp(60.0)
        r.take()
        r.set_db(system="stopping", fail_start=True)  # SteamOS refuses to start units while shutting down
        r.stop()
        self.assertEqual(r.pwm(), fd.VALVE_STOP_PWM)
        self.assertNotIn("start " + fd.VALVE_UNIT, r.calls()[-3:])

    def test_shutdown_while_hot_keeps_the_floor(self):
        r = self.r
        r.start()
        r.set_temp(84.0)
        r.take()
        r.set_db(system="stopping", fail_start=True)
        r.stop()
        self.assertEqual(r.pwm(), fd.target_pwm(fd.FLOOR, 84.0))

    def test_stop_hands_back(self):
        r = self.r
        r.start()
        r.take()
        r.stop()
        self.assertEqual(r.valve(), "active")

    def test_internal_error_hands_back(self):
        r = self.r
        r.start()
        r.take()
        orig = r.d.tick_framefan
        r.d.tick_framefan = lambda *a: (_ for _ in ()).throw(KeyError("boom"))
        self.assertTrue(r.wait(lambda: r.valve() == "active", 2))
        r.d.tick_framefan = orig

    def test_self_removal_when_uninstalled(self):
        r = self.r
        marker = os.path.join(r.dir, "removed")
        r.w(os.path.join(r.dir, "uninstall-root.sh"), "#!/bin/sh\ntouch %s\n" % marker)
        fake_run = os.path.join(r.dir, "bin")
        os.makedirs(fake_run)
        r.w(os.path.join(fake_run, "systemd-run"), '#!/bin/sh\nwhile [ "${1#--}" != "$1" ]; do shift; done\nexec "$@"\n')
        os.chmod(os.path.join(fake_run, "systemd-run"), 0o755)
        old = os.environ["PATH"]
        os.environ["PATH"] = fake_run + ":" + old
        try:
            r.start()
            r.d.app_checked = -1e9
            os.unlink(os.path.join(r.home, ".local/share/framefan/app/framefan"))
            orig = r.d.check_app

            def fast(now):
                r.d.app_checked = -1e9
                orig(now)
            r.d.check_app = fast
            self.assertTrue(r.wait(lambda: os.path.exists(marker), 3))
        finally:
            os.environ["PATH"] = old


if __name__ == "__main__":
    if os.geteuid() != 0:
        print("skipped: the daemon tests chown files and must run as root (CI and Docker do)")
        sys.exit(0)
    unittest.main(verbosity=2)
