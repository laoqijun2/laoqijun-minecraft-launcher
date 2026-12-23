#!/usr/bin/env python3
"""Shared helpers for the ticket-30 Qt UI benchmark.

Runs real release binaries on an isolated Xvfb display with isolated HOME/XDG dirs.
No system desktop, no user data and no upstream game binaries are touched; the real
Minecraft 1.20.1 files under <repo>/build/real-test are only read (through read-only
instances) and copied nowhere.
"""
import hashlib
import json
import os
import random
import re
import resource
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

from PIL import Image
from Xlib import X, XK, display
from Xlib.ext import xtest

import fixture as _fixture

build_fixture = _fixture.build_fixture

WORKTREE = Path(__file__).resolve().parents[2]
REPO = WORKTREE.parents[2]
BUILD = WORKTREE / "build"
OUT = BUILD / "ticket-30-bench"
REAL_TEST = REPO / "build" / "real-test"
REAL_GAME = REAL_TEST / "game"
REAL_VERSION = REAL_GAME / "versions" / "1.20.1"
REAL_JAVA = REAL_TEST / "java" / "java-runtime-gamma-linux" / "bin" / "java"

PROD_APP = BUILD / "app" / "local-launcher"
QUICK_APP = BUILD / "bench-quick" / "bench-quick"
WIDGETS_APP = BUILD / "bench-widgets" / "bench-widgets"
FIXTURE_PY = WORKTREE / "bench" / "scripts" / "fixture.py"

DISPLAY_NAME = os.environ.get("BENCH_DISPLAY", ":85")
SCREEN = "1280x1024x24"
CLK_TCK = os.sysconf(os.sysconf_names["SC_CLK_TCK"])


def xvfb_launcher():
    candidates = [
        os.environ.get("BENCH_XVFB"),
        str(WORKTREE.parent / "ticket-17-validation" / "build" / "xvfb" / "start-xvfb.sh"),
        str(REPO / "build" / "worktrees" / "ticket-17-validation" / "build" / "xvfb" / "start-xvfb.sh"),
        str(REPO / "build" / "xvfb" / "start-xvfb.sh"),
    ]
    for candidate in candidates:
        if candidate and os.path.exists(candidate):
            return candidate
    raise RuntimeError("no Xvfb launcher found; set BENCH_XVFB (ticket-17 build/xvfb/start-xvfb.sh)")


def _display_active(name):
    try:
        probe = subprocess.run(["xdpyinfo", "-display", name], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, timeout=1.5)
        return probe.returncode == 0
    except Exception:
        return False


class Xvfb:
    """Start an isolated Xvfb, preferring :85 but skipping a display another process owns.

    Other agents share the workspace and may run their own X servers; this keeps each
    benchmark run on its own display (the chosen name is exported as benchlib.DISPLAY_NAME
    and used by Desktop/make_env from then on).
    """

    def __init__(self, display_name=None, screen=SCREEN):
        self.requested = display_name
        self.screen = screen
        self.proc = None
        self.display_name = None

    def __enter__(self):
        global DISPLAY_NAME
        os.makedirs("/tmp/.X11-unix", exist_ok=True)
        preferred = self.requested or os.environ.get("BENCH_DISPLAY") or ":85"
        candidates = [preferred]
        for number in range(85, 100):
            name = ":%d" % number
            if name not in candidates:
                candidates.append(name)
        for name in candidates:
            if _display_active(name):
                continue  # owned by another process; do not share a display
            log = open(OUT / "xvfb.log", "ab")
            proc = subprocess.Popen([xvfb_launcher(), name, "-screen", "0", self.screen,
                                     "-nolisten", "tcp"], stdout=log, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    break
                if _display_active(name):
                    self.proc = proc
                    self.display_name = name
                    DISPLAY_NAME = name
                    return self
                time.sleep(0.15)
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    proc.kill()
        raise RuntimeError("could not start an isolated Xvfb on any of %s" % candidates[:4])

    def __exit__(self, *exc):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        return False


def loadavg():
    return os.getloadavg()


def now_iso():
    return time.strftime("%Y-%m-%dT%H:%M:%S%z")


def offline_uuid(name):
    digest = bytearray(hashlib.md5(("OfflinePlayer:" + name).encode()).digest())
    digest[6] = (digest[6] & 0x0F) | 0x30
    digest[8] = (digest[8] & 0x3F) | 0x80
    hexed = digest.hex()
    return "%s-%s-%s-%s-%s" % (hexed[:8], hexed[8:12], hexed[12:16], hexed[16:20], hexed[20:32])


def seed_data(data_dir, home_dir, *, accounts=("Steve", "Alex"), selected_account="Steve",
              window_preference="keep", instances=None, selected_instance="survival",
              version_directory=None, game_root=None, game_version="1.20.1"):
    """Seed an isolated app data dir with owned instances that read the real 1.20.1 baseline."""
    data_dir = Path(data_dir)
    home_dir = Path(home_dir)
    base = data_dir / "Local Launcher"
    (base / "instances").mkdir(parents=True, exist_ok=True)
    home_dir.mkdir(parents=True, exist_ok=True)
    account_list = [{"name": name, "uuid": offline_uuid(name)} for name in accounts]
    chosen_account = next((a["uuid"] for a in account_list if a["name"] == selected_account), "")
    (base / "accounts.json").write_text(json.dumps({
        "schema": 1, "selected": chosen_account, "accounts": account_list}, ensure_ascii=False, indent=2))
    if instances is None:
        instances = [
            {"id": "survival", "name": "生存实例"},
            {"id": "creative", "name": "创造实例"},
            {"id": "redstone", "name": "红石实例"},
        ]
    items = []
    for item in instances:
        iid = item["id"]
        items.append({
            "id": iid, "name": item["name"], "version": game_version,
            "versionDirectory": str(version_directory or REAL_VERSION),
            "gameRoot": str(game_root or REAL_GAME),
            "javaExecutable": str(REAL_JAVA), "javaChoice": "",
        })
        for sub in ("saves", "mods", "config"):
            (base / "instances" / iid / sub).mkdir(parents=True, exist_ok=True)
    (base / "instances.json").write_text(json.dumps({
        "schema": 2, "selected": selected_instance, "instances": items}, ensure_ascii=False, indent=2))
    (base / "window.json").write_text(json.dumps({
        "schema": 1, "preference": window_preference}, indent=2))
    return base


def make_env(home_dir, data_dir, cache_dir, extra=None):
    env = dict(os.environ)
    env.update({
        "HOME": str(home_dir),
        "XDG_DATA_HOME": str(data_dir),
        "XDG_CACHE_HOME": str(cache_dir),
        "XDG_CONFIG_HOME": str(Path(home_dir) / ".config"),
        "DISPLAY": DISPLAY_NAME,
        "QT_QPA_PLATFORM": "xcb",
        "LIBGL_ALWAYS_SOFTWARE": "1",
        "ALSOFT_DRIVERS": "null",
        "QT_QPA_PLATFORMTHEME": "",
        "XDG_CURRENT_DESKTOP": "",
    })
    env.pop("WAYLAND_DISPLAY", None)
    if extra:
        env.update({k: str(v) for k, v in extra.items()})
    return env


def read_proc(pid):
    """Return utime+stime seconds and VmRSS kB for a process; None if it vanished."""
    try:
        with open("/proc/%d/stat" % pid, "r") as f:
            stat = f.read()
        close = stat.rfind(")")
        fields = stat[close + 2:].split()
        utime = int(fields[11]) / CLK_TCK
        stime = int(fields[12]) / CLK_TCK
        rss = 0
        with open("/proc/%d/status" % pid, "r") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    rss = int(line.split()[1])
                    break
        return {"cpu": utime + stime, "rss_kb": rss}
    except (FileNotFoundError, ProcessLookupError, IndexError, ValueError):
        return None


def child_pids(pid):
    try:
        with open("/proc/%d/task/%d/children" % (pid, pid), "r") as f:
            return [int(part) for part in f.read().split() if part.isdigit()]
    except (FileNotFoundError, ProcessLookupError, PermissionError):
        return []


def pid_alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


class ProcSampler:
    """Sample RSS/CPU of one or more pids in a background thread."""

    def __init__(self, pids, interval=0.05):
        self.pids = list(pids)
        self.interval = interval
        self.stop_event = threading.Event()
        self.samples = {}
        self.thread = None

    def start(self):
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _run(self):
        while not self.stop_event.is_set():
            for pid in list(self.pids):
                snapshot = read_proc(pid)
                if snapshot is not None:
                    self.samples.setdefault(pid, []).append(snapshot)
            time.sleep(self.interval)

    def add_pid(self, pid):
        self.pids.append(pid)

    def finish(self):
        self.stop_event.set()
        if self.thread:
            self.thread.join(timeout=2)

    def summary(self, pid=None):
        result = {}
        for target, samples in self.samples.items():
            if pid is not None and target != pid:
                continue
            if not samples:
                continue
            rss = [s["rss_kb"] for s in samples]
            cpu = [s["cpu"] for s in samples]
            result[target] = {
                "rss_avg_kb": round(statistics.mean(rss), 1),
                "rss_max_kb": max(rss),
                "cpu_total_s": round(cpu[-1] - cpu[0], 3) if len(cpu) > 1 else 0.0,
            }
        return result


class Desktop:
    def __init__(self):
        self.display = display.Display(DISPLAY_NAME)
        self.root = self.display.screen().root

    def close(self):
        try:
            self.display.close()
        except Exception:
            pass

    # ---- input -----------------------------------------------------------
    def click(self, x, y, button=1, pause=0.02):
        self.root.warp_pointer(int(x), int(y))
        self.display.sync()
        time.sleep(pause)
        xtest.fake_input(self.display, X.ButtonPress, button)
        self.display.sync()
        xtest.fake_input(self.display, X.ButtonRelease, button)
        self.display.sync()

    def wheel(self, x, y, clicks=1, direction="down", pause=0.02):
        self.root.warp_pointer(int(x), int(y))
        self.display.sync()
        time.sleep(pause)
        button = 5 if direction == "down" else 4
        for _ in range(clicks):
            xtest.fake_input(self.display, X.ButtonPress, button)
            self.display.sync()
            xtest.fake_input(self.display, X.ButtonRelease, button)
            self.display.sync()

    def key(self, name, pause=0.02):
        keysym = XK.string_to_keysym(name)
        keycode = self.display.keysym_to_keycode(keysym)
        xtest.fake_input(self.display, X.KeyPress, keycode)
        self.display.sync()
        xtest.fake_input(self.display, X.KeyRelease, keycode)
        self.display.sync()
        time.sleep(pause)

    # ---- windows ---------------------------------------------------------
    def _window_name(self, window):
        try:
            prop = window.get_full_property(self.display.intern_atom("_NET_WM_NAME"),
                                            self.display.intern_atom("UTF8_STRING"))
            if prop is not None and prop.value:
                return prop.value.decode("utf-8", "replace")
        except Exception:
            pass
        try:
            name = window.get_wm_name()
            if isinstance(name, bytes):
                return name.decode("utf-8", "replace")
            if name:
                return name
        except Exception:
            pass
        return ""

    def _window_pid(self, window):
        try:
            prop = window.get_full_property(self.display.intern_atom("_NET_WM_PID"),
                                            X.AnyPropertyType)
            if prop is not None and prop.value:
                return int(prop.value[0])
        except Exception:
            pass
        return None

    def windows(self, viewable_only=True):
        found = []

        def walk(window, depth=0):
            if depth > 8:
                return
            try:
                children = window.query_tree().children
            except Exception:
                return
            for child in children:
                try:
                    attributes = child.get_attributes()
                    if not viewable_only or attributes.map_state == X.IsViewable:
                        geometry = child.get_geometry()
                        found.append({
                            "id": child.id,
                            "name": self._window_name(child),
                            "pid": self._window_pid(child),
                            "viewable": attributes.map_state == X.IsViewable,
                            "x": geometry.x, "y": geometry.y,
                            "width": geometry.width, "height": geometry.height,
                            "window": child,
                        })
                except Exception:
                    pass
                walk(child, depth + 1)

        walk(self.root)
        return found

    def find_window(self, title=None, pid=None, viewable_only=False):
        for info in self.windows(viewable_only=viewable_only):
            if title is not None and title not in info["name"]:
                continue
            if pid is not None and info["pid"] != pid:
                continue
            return info
        return None

    def wait_window(self, title=None, pid=None, viewable=True, timeout=10.0, exclude_ids=None):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for info in self.windows(viewable_only=False):
                if exclude_ids and info["id"] in exclude_ids:
                    continue
                if title is not None and title not in info["name"]:
                    continue
                if pid is not None and info["pid"] != pid:
                    continue
                if viewable and not info["viewable"]:
                    continue
                return info
            time.sleep(0.02)
        return None

    def map_state(self, window_id):
        for info in self.windows(viewable_only=False):
            if info["id"] == window_id:
                return info["viewable"]
        return None

    def raise_window(self, title):
        """Raise the first mapping window whose title contains `title` (no WM on Xvfb)."""
        for info in self.windows(viewable_only=False):
            if title in info["name"]:
                info["window"].configure(stack_mode=X.Above)
                self.display.sync()
                time.sleep(0.06)
                return info
        return None

    def close_window(self, window):
        wm_protocols = self.display.intern_atom("WM_PROTOCOLS")
        wm_delete = self.display.intern_atom("WM_DELETE_WINDOW")
        from Xlib.protocol import event as xevent
        message = xevent.ClientMessage(
            window=window, client_type=wm_protocols,
            data=(32, [wm_delete, X.CurrentTime, 0, 0, 0]))
        window.send_event(message, event_mask=X.NoEventMask)
        self.display.sync()

    # ---- pixel feedback --------------------------------------------------
    def region_hash(self, rect):
        x, y, w, h = [int(round(v)) for v in rect]
        x = max(0, x)
        y = max(0, y)
        w = max(1, w)
        h = max(1, h)
        image = self.root.get_image(x, y, w, h, X.ZPixmap, 0xFFFFFFFF)
        return hashlib.md5(image.data).digest()

    def wait_region_change(self, rect, before, timeout=1.5, interval=0.004):
        started = time.monotonic()
        while time.monotonic() - started < timeout:
            if self.region_hash(rect) != before:
                return time.monotonic() - started
            time.sleep(interval)
        return None

    def screenshot(self, window_id, path):
        subprocess.run(["import", "-window", hex(window_id), str(path)], check=False,
                       env={**os.environ, "DISPLAY": DISPLAY_NAME},
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    @staticmethod
    def screen_stats(path):
        try:
            image = Image.open(path).convert("RGB").resize((64, 36))
        except Exception:
            return 0.0, 0.0, 0.0
        pixels = list(image.getdata())
        brightness = sum(sum(p) / 3.0 for p in pixels) / len(pixels)
        colorful = sum(1 for p in pixels if max(p) - min(p) > 25) / len(pixels)
        red = sum(1 for p in pixels if p[0] > p[1] + 60 and p[0] > p[2] + 60) / len(pixels)
        return brightness, colorful, red


class App:
    """A running launcher process with parsed stdout markers and X11 helpers."""

    def __init__(self, argv, env, log_path, name=""):
        self.argv = argv
        self.name = name
        self.log_path = Path(log_path)
        self.log_path.parent.mkdir(parents=True, exist_ok=True)
        self.raw_lines = []
        self.targets = {}
        self.state = {}
        self.paint_ms = None
        self.restore = None
        self.lock = threading.Lock()
        self.log_file = open(self.log_path, "w")
        self.proc = subprocess.Popen([str(a) for a in argv], env=env,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     text=True, encoding="utf-8", errors="replace", bufsize=1)
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.proc.stdout:
            self.log_file.write(line)
            self.log_file.flush()
            self.raw_lines.append(line.rstrip("\n"))
            line = line.rstrip("\n")
            if "first interactive paint:" in line:
                match = re.search(r"first interactive paint: ([0-9.]+) ms", line)
                if match:
                    self.paint_ms = float(match.group(1))
            elif line.startswith("restore report:"):
                match = re.search(r"ready=(\d) version=(\S*) java=(\S*) issues=(\d+) at ([0-9.]+) ms", line)
                if match:
                    self.restore = {"ready": match.group(1) == "1", "version": match.group(2),
                                    "java": match.group(3), "issues": int(match.group(4)),
                                    "ms": float(match.group(5))}
            elif line.startswith("BENCH_TARGETS "):
                try:
                    with self.lock:
                        self.targets = json.loads(line[len("BENCH_TARGETS "):])
                except Exception:
                    pass
            elif line.startswith("BENCH_STATE "):
                try:
                    with self.lock:
                        self.state = json.loads(line[len("BENCH_STATE "):])
                except Exception:
                    pass

    def wait(self, predicate, timeout=10.0, desc="condition", interval=0.01):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with self.lock:
                if predicate(self):
                    return True
            if self.proc.poll() is not None:
                # Give the reader a moment to flush the final lines.
                time.sleep(0.05)
                with self.lock:
                    if predicate(self):
                        return True
                break
            time.sleep(interval)
        tail = "\n".join(self.raw_lines[-12:])
        raise TimeoutError("timed out waiting for %s; state=%s\nlast output:\n%s"
                           % (desc, json.dumps(self.state, ensure_ascii=False), tail))

    def wait_paint(self, timeout=15.0):
        self.wait(lambda app: app.paint_ms is not None, timeout, "first paint")
        return self.paint_ms

    def wait_restore(self, timeout=60.0):
        self.wait(lambda app: app.restore is not None, timeout, "restore report")
        return self.restore

    def wait_target(self, role, timeout=10.0):
        def present(app):
            value = app.targets.get(role)
            return bool(value)
        self.wait(present, timeout, "target %s" % role)
        return self.target_value(role)

    def target_value(self, role):
        with self.lock:
            return self.targets.get(role)

    def point(self, role):
        value = self.wait_target(role)
        if len(value) == 2:
            return value[0], value[1]
        if len(value) == 4:
            return value[0] + value[2] / 2.0, value[1] + value[3] / 2.0
        raise ValueError("bad target %r for %s" % (value, role))

    def rect(self, role):
        value = self.wait_target(role)
        if len(value) == 4:
            return value
        raise ValueError("bad rect %r for %s" % (value, role))

    def wait_state(self, predicate, timeout=10.0, desc="state"):
        self.wait(lambda app: predicate(app.state), timeout, desc)
        with self.lock:
            return dict(self.state)

    def wait_exit(self, timeout=15.0):
        return self.proc.wait(timeout=timeout)

    def stop(self, timeout=5.0):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=timeout)
        try:
            self.reader.join(timeout=1.0)
        except Exception:
            pass
        try:
            self.log_file.close()
        except Exception:
            pass

    def kill(self):
        if self.proc.poll() is None:
            self.proc.kill()
        try:
            self.proc.wait(timeout=3)
        except Exception:
            pass
        try:
            self.log_file.close()
        except Exception:
            pass


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class FixtureServer:
    def __init__(self, directory, port, rate_bytes=0, manifest_delay_ms=0, name="server"):
        self.directory = directory
        self.port = port
        self.rate_bytes = rate_bytes
        self.manifest_delay_ms = manifest_delay_ms
        self.log_path = Path(directory) / ("%s-requests.jsonl" % name)
        if self.log_path.exists():
            self.log_path.unlink()
        self.proc = None

    def __enter__(self):
        self.proc = subprocess.Popen(
            [sys.executable, str(FIXTURE_PY), "serve", "--dir", str(self.directory),
             "--port", str(self.port), "--log", str(self.log_path),
             "--rate-bytes", str(self.rate_bytes),
             "--manifest-delay-ms", str(self.manifest_delay_ms)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            try:
                with socket.create_connection(("127.0.0.1", self.port), timeout=0.2):
                    return self
            except OSError:
                time.sleep(0.05)
        raise RuntimeError("fixture server did not start")

    def __exit__(self, *exc):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        return False

    def requests(self):
        if not self.log_path.exists():
            return []
        records = []
        with open(self.log_path) as f:
            for line in f:
                line = line.strip()
                if line:
                    try:
                        records.append(json.loads(line))
                    except Exception:
                        pass
        return records


def stats(values):
    if not values:
        return {"n": 0}
    values = sorted(values)
    return {
        "n": len(values),
        "median": round(statistics.median(values), 2),
        "mean": round(statistics.mean(values), 2),
        "min": round(values[0], 2),
        "max": round(values[-1], 2),
    }


def append_jsonl(path, record):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "a") as f:
        f.write(json.dumps(record, ensure_ascii=False) + "\n")


def write_json(path, payload):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w") as f:
        json.dump(payload, f, ensure_ascii=False, indent=2)


def fresh_dirs(root, name, seed=True):
    root = Path(root) / name
    if root.exists():
        shutil.rmtree(root)
    home = root / "home"
    data = root / "data"
    cache = root / "cache"
    for path in (home, data, cache):
        path.mkdir(parents=True, exist_ok=True)
    if seed:
        seed_data(data, home)
    return home, data, cache
