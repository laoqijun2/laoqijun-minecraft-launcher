#!/usr/bin/env python3
"""Ticket 30: idle / game-running CPU+RSS and the three window behaviours with real 1.20.1.

Uses the real Minecraft 1.20.1 baseline under <repo>/build/real-test as a read-only
game directory and Java 17.0.21.1, owned instances in an isolated XDG_DATA_HOME, and
an isolated Xvfb :85 display with Mesa llvmpipe. The launcher window is driven through
real XTest clicks; the game is the real client window ("Minecraft 1.20.1").
"""
import argparse
import json
import os
import shutil
import signal
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT / os.environ.get("BENCH_GAME_SUBDIR", "game")
CANDIDATES = {
    "widgets": {"label": "Qt Widgets (production local-launcher)",
                "app": B.PROD_APP, "env": {}, "bench": False, "data": "widgets"},
    "quick-sw": {"label": "Qt Quick candidate (software backend)",
                 "app": B.QUICK_APP, "env": {"QT_QUICK_BACKEND": "software"},
                 "bench": True, "data": "quick-sw"},
}
PREFERENCES = {"idle": "keep", "keep": "keep", "hide": "hide-until-exit",
               "quit": "quit-on-success"}


def launcher_window(desktop, pid):
    return desktop.find_window("本地游戏 · 启动前检查", pid=pid, viewable_only=False)


def close_and_wait(desktop, app, launcher, timeout=15):
    if launcher is not None:
        desktop.close_window(launcher["window"])
    started = time.monotonic()
    try:
        app.wait_exit(timeout=timeout)
        return round((time.monotonic() - started) * 1000, 1)
    except Exception:
        return None


def game_window(desktop, launcher_pid):
    for info in desktop.windows(viewable_only=False):
        if "Minecraft" in info["name"] and info["pid"] != launcher_pid:
            return info
    return None


def find_game_pid(desktop, app):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        win = game_window(desktop, app.proc.pid)
        if win and win["pid"]:
            return win["pid"]
        children = B.child_pids(app.proc.pid)
        if children:
            return children[0]
        time.sleep(0.05)
    return None


def is_main_menu(brightness, colorful, red):
    """Distinguish the 1.20.1 main menu from the red Mojang splash and onboarding.

    Measured on reference captures: main menu brightness ~74, colorful ~0.27, red-dominant
    pixels ~0.08; Mojang splash ~125 / 0.98 / 0.95; onboarding ~50 / 0.13 / 0.00.
    """
    return red < 0.25 and colorful > 0.20 and 35 < brightness < 115


def wait_title(desktop, win, trial_dir, timeout=120, launcher_pid=None, launcher_window_id=None,
               hidden_mode=False):
    """Wait until the game window actually shows the main menu (not splash/onboarding)."""
    probe = trial_dir / "probe.png"
    title_path = trial_dir / "game-main-menu.png"
    # Xvfb has no compositor: an overlapping launcher window would leak into the game
    # window's XGetImage pixels, so raise the real game window before sampling it.
    for info in desktop.windows(viewable_only=False):
        if info["id"] == win["id"]:
            info["window"].configure(stack_mode=0)  # X.Above == 0
            desktop.display.sync()
            break
    started = time.monotonic()
    t_hidden = None
    stable = 0
    last = None
    while time.monotonic() - started < timeout:
        if launcher_pid is not None and hidden_mode and t_hidden is None:
            if not desktop.map_state(launcher_window_id):
                t_hidden = time.monotonic()
        if hidden_mode and launcher_pid is not None and t_hidden is None:
            # While the launcher window is still mapped it overlaps the game window and
            # XGetImage would return launcher pixels; wait for the hide before sampling.
            time.sleep(0.15)
            continue
        current = game_window(desktop, launcher_pid) if launcher_pid is not None else None
        if current is not None and desktop.map_state(current["id"]):
            win = current
        desktop.screenshot(win["id"], probe)
        brightness, colorful, red = B.Desktop.screen_stats(probe)
        last = {"brightness": round(brightness, 1), "colorful": round(colorful, 2),
                "red": round(red, 2)}
        if is_main_menu(brightness, colorful, red):
            stable += 1
            if stable >= 2:
                desktop.screenshot(win["id"], title_path)
                return {"title_ms": round((time.monotonic() - started) * 1000, 1),
                        "hidden_at_ms": None if t_hidden is None
                        else round((t_hidden - started) * 1000, 1),
                        **last, "screenshot": str(title_path)}
        else:
            stable = 0
        time.sleep(0.2)
    return {"title_ms": None, "screenshot": str(probe), "last_stats": last}


def run_mode(candidate, mode, trial, seconds):
    spec = CANDIDATES[candidate]
    trial_dir = ROOT / "runs" / ("%s-%s-%02d" % (candidate, mode, trial))
    if trial_dir.exists():
        shutil.rmtree(trial_dir)
    home = trial_dir / "home"
    data = trial_dir / "data"
    cache = trial_dir / "cache"
    for path in (home, data, cache):
        path.mkdir(parents=True, exist_ok=True)
    B.seed_data(data, home, window_preference=PREFERENCES[mode])
    # Skip the first-run accessibility onboarding screen so the main menu is reached
    # without an extra click; options.txt comes from our own earlier real run.
    options_source = B.REAL_TEST / "instance" / "options.txt"
    if options_source.is_file():
        base = data / "Local Launcher" / "instances"
        for instance_dir in base.iterdir() if base.is_dir() else []:
            if instance_dir.is_dir():
                shutil.copyfile(options_source, instance_dir / "options.txt")
    env = B.make_env(home, data, cache, spec["env"])
    log_file = trial_dir / "launcher.log"
    result = {"candidate": candidate, "mode": mode, "trial": trial,
              "preference": PREFERENCES[mode], "at": B.now_iso(),
              "load_start": list(B.loadavg())}
    desktop = None
    app = None
    sampler = None
    game_pid = None
    launcher_win = None
    game_win = None
    with B.Xvfb():
        desktop = B.Desktop()
        try:
            app = B.App([spec["app"], "--measure-restore"] + (["--bench-coords"] if spec["bench"] else []),
                        env, log_file, name=candidate)
            app.wait_restore(timeout=60)
            if spec["bench"]:
                app.wait_state(lambda s: s.get("launchEnabled"), timeout=15, desc="home ready")
            result["paint_ms"] = app.paint_ms
            result["launcher_pid"] = app.proc.pid
            result["ready_ms"] = app.restore["ms"]
            launcher_win = launcher_window(desktop, app.proc.pid)
            if launcher_win is None:
                raise RuntimeError("launcher window not found")
            launcher_id = launcher_win["id"]
            result["launcher_window"] = [launcher_win["x"], launcher_win["y"],
                                         launcher_win["width"], launcher_win["height"]]

            if mode == "idle":
                time.sleep(1.0)
                sampler = B.ProcSampler([app.proc.pid], interval=0.02)
                sampler.start()
                time.sleep(seconds)
                sampler.finish()
                result["resources"] = sampler.summary(app.proc.pid)
                result["load_during"] = list(B.loadavg())
                result["window_viewable"] = desktop.map_state(launcher_id)
                result["close_ms"] = close_and_wait(desktop, app, launcher_window(desktop, app.proc.pid))
                result["launcher_exit_code"] = app.proc.poll()
                time.sleep(0.3)
                result["residual_launcher_process"] = B.pid_alive(app.proc.pid)
                return result

            # Real launch: click the actual "启动游戏" button.
            if spec["bench"]:
                lx, ly = app.point("launchButton")
                title_region = app.rect("titleRegion")
            else:
                lx = launcher_win["x"] + launcher_win["width"] - 34 - 66
                ly = launcher_win["y"] + launcher_win["height"] - 26 - 23
                title_region = [64, 144, 776, 41]
            before = desktop.region_hash(title_region)
            t_click = time.monotonic()
            desktop.click(lx, ly)
            ui_latency = desktop.wait_region_change(title_region, before, timeout=8.0)
            result["click_to_ui_ms"] = None if ui_latency is None else round(ui_latency * 1000, 1)

            # Wait for the real game window; record when it becomes viewable.
            win = None
            deadline = time.monotonic() + 150
            while time.monotonic() < deadline:
                win = game_window(desktop, app.proc.pid)
                if win is not None and win["viewable"]:
                    break
                if mode == "quit" and app.proc.poll() is not None and win is None:
                    pass
                time.sleep(0.02)
            t_window = time.monotonic()
            result["click_to_game_window_ms"] = round((t_window - t_click) * 1000, 1)
            if win is None:
                result["error"] = "game window did not appear"
                if app.proc.poll() is not None:
                    result["launcher_exit_code"] = app.proc.poll()
                return result
            game_win = win
            game_pid = find_game_pid(desktop, app) or win["pid"]
            result["game_pid"] = game_pid
            time.sleep(0.3)
            game_win = game_window(desktop, app.proc.pid) or win

            if mode == "quit":
                # Launcher must exit once the game is reported running; the game must live on.
                exit_started = time.monotonic()
                try:
                    app.wait_exit(timeout=150)
                    result["launcher_exit_ms"] = round((time.monotonic() - exit_started) * 1000, 1)
                except Exception:
                    result["launcher_exit_ms"] = None
                    result["error"] = "launcher did not exit in quit mode"
                result["launcher_exit_code"] = app.proc.poll()
                time.sleep(1.0)
                result["launcher_residual_process"] = B.pid_alive(app.proc.pid)
                result["launcher_residual_window"] = (launcher_window(desktop, app.proc.pid) is not None)
                result["game_alive_after_launcher_exit"] = B.pid_alive(game_pid) if game_pid else None
                current = game_window(desktop, app.proc.pid)
                result["game_window_after_launcher_exit"] = bool(current and current["viewable"])
                title = wait_title(desktop, current or win, trial_dir, timeout=90)
                result["title"] = title
                result["click_to_title_ms"] = (None if title.get("title_ms") is None
                                               else round(result["click_to_game_window_ms"] + title["title_ms"], 1))
                desktop.screenshot((current or win)["id"], trial_dir / "game-after-quit.png")
                if current:
                    desktop.close_window(current["window"])
                close_deadline = time.monotonic() + 20
                while time.monotonic() < close_deadline:
                    if game_pid and not B.pid_alive(game_pid):
                        break
                    time.sleep(0.1)
                result["game_alive_after_close"] = B.pid_alive(game_pid) if game_pid else None
                if game_pid and B.pid_alive(game_pid):
                    try:
                        os.kill(game_pid, signal.SIGKILL)
                    except Exception:
                        pass
                return result

            # keep / hide: wait for the main menu, then measure launcher+game for `seconds`.
            # In keep mode the mapped launcher window overlaps the 854x480 game window on
            # the 1280x1024 Xvfb screen and there is no compositor, so the game's main menu
            # cannot be sampled from X pixels. Hide/quit modes (launcher unmapped/exited)
            # provide the click -> main-menu measurement; keep mode records window mapping
            # and resources, matching the window-visible result of ticket 17.
            if mode == "keep":
                title = {"title_ms": None,
                         "note": "launcher window stays mapped over the game window on Xvfb; "
                                 "main menu timing sampled in hide/quit modes"}
            else:
                title = wait_title(desktop, game_win, trial_dir, timeout=110,
                                   launcher_pid=app.proc.pid, launcher_window_id=launcher_id,
                                   hidden_mode=True)
            result["title"] = title
            if title.get("title_ms") is not None:
                result["click_to_title_ms"] = round(result["click_to_game_window_ms"] + title["title_ms"], 1)
            if mode == "keep":
                result["launcher_viewable_during_game"] = desktop.map_state(launcher_id)
                result["launcher_hidden_ms"] = None
            else:
                if title.get("hidden_at_ms") is not None:
                    result["launcher_hidden_ms"] = round(
                        result["click_to_game_window_ms"] + title["hidden_at_ms"], 1)
                    t_hidden = True
                else:
                    hide_deadline = time.monotonic() + 20
                    t_hidden = None
                    while time.monotonic() < hide_deadline:
                        if not desktop.map_state(launcher_id):
                            t_hidden = time.monotonic()
                            break
                        time.sleep(0.02)
                    result["launcher_hidden_ms"] = (None if t_hidden is None
                                                    else round((t_hidden - t_click) * 1000, 1))
                if t_hidden is not None:
                    if title.get("title_ms") is not None:
                        shutil.copyfile(title["screenshot"],
                                        trial_dir / "game-while-launcher-hidden.png")
                    else:
                        desktop.screenshot(game_win["id"],
                                           trial_dir / "game-while-launcher-hidden.png")
                else:
                    result["error"] = "launcher did not hide in hide mode"

            sampler = B.ProcSampler([app.proc.pid] + ([game_pid] if game_pid else []), interval=0.05)
            sampler.start()
            time.sleep(seconds)
            sampler.finish()
            result["load_during"] = list(B.loadavg())
            result["resources"] = sampler.summary()
            result["launcher_viewable_after_sample"] = desktop.map_state(launcher_id)
            result["game_process_alive_during_sample"] = B.pid_alive(game_pid) if game_pid else None

            # Close the real game window normally and observe the launcher.
            current = game_window(desktop, app.proc.pid)
            t_close = time.monotonic()
            if current:
                desktop.close_window(current["window"])
            deadline = time.monotonic() + 90
            while time.monotonic() < deadline:
                if game_pid and not B.pid_alive(game_pid):
                    break
                time.sleep(0.05)
            result["game_close_ms"] = round((time.monotonic() - t_close) * 1000, 1)
            result["game_alive_after_close"] = B.pid_alive(game_pid) if game_pid else None
            if game_pid and B.pid_alive(game_pid):
                try:
                    os.kill(game_pid, signal.SIGKILL)
                except Exception:
                    pass
            if mode == "hide":
                deadline = time.monotonic() + 20
                t_restore = None
                while time.monotonic() < deadline:
                    if desktop.map_state(launcher_id):
                        t_restore = time.monotonic()
                        break
                    time.sleep(0.02)
                result["launcher_restored_ms"] = (None if t_restore is None
                                                  else round((t_restore - t_click) * 1000, 1))
                result["launcher_restored_after_game_end"] = t_restore is not None
                if t_restore is not None:
                    desktop.screenshot(launcher_id, trial_dir / "launcher-restored.png")
            else:
                result["launcher_still_viewable_after_game_end"] = desktop.map_state(launcher_id)
                desktop.screenshot(launcher_id, trial_dir / "launcher-keep-after-game-end.png")
            result["launcher_alive_after_game_end"] = B.pid_alive(app.proc.pid)
            time.sleep(0.3)
            result["close_ms"] = close_and_wait(desktop, app, launcher_window(desktop, app.proc.pid))
            result["launcher_exit_code"] = app.proc.poll()
            time.sleep(0.2)
            result["residual_launcher_process"] = B.pid_alive(app.proc.pid)
            return result
        except Exception as error:  # noqa: BLE001
            result["error"] = repr(error)
            if app is not None:
                result["launcher_exit_code"] = app.proc.poll()
                with app.lock:
                    result["state_at_error"] = dict(app.state)
            return result
        finally:
            if sampler is not None:
                try:
                    sampler.finish()
                except Exception:
                    pass
            if game_pid and B.pid_alive(game_pid):
                try:
                    os.kill(game_pid, signal.SIGKILL)
                except Exception:
                    pass
            if app is not None:
                app.stop()
            if desktop is not None:
                desktop.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--candidates", default="widgets,quick-sw")
    parser.add_argument("--modes", default="idle,keep,hide,quit")
    parser.add_argument("--seconds", type=float, default=12.0)
    parser.add_argument("--trials", type=int, default=1)
    args = parser.parse_args()
    ROOT.mkdir(parents=True, exist_ok=True)
    raw_path = ROOT / "raw.jsonl"
    if raw_path.exists():
        raw_path.unlink()
    candidates = [c.strip() for c in args.candidates.split(",") if c.strip()]
    modes = [m.strip() for m in args.modes.split(",") if m.strip()]
    records = []
    for trial in range(args.trials):
        for mode in modes:
            order = candidates[trial % len(candidates):] + candidates[:trial % len(candidates)]
            for candidate in order:
                print("run", candidate, mode, "trial", trial, "load=%.2f" % B.loadavg()[0], flush=True)
                record = run_mode(candidate, mode, trial, args.seconds)
                records.append(record)
                B.append_jsonl(raw_path, record)
                summary = {k: record.get(k) for k in (
                    "paint_ms", "ready_ms", "click_to_ui_ms", "click_to_game_window_ms",
                    "click_to_title_ms", "launcher_hidden_ms", "launcher_restored_ms",
                    "launcher_exit_ms", "close_ms", "launcher_exit_code",
                    "residual_launcher_process", "game_alive_after_launcher_exit",
                    "launcher_viewable_during_game", "launcher_viewable_after_sample",
                    "launcher_restored_after_game_end", "launcher_still_viewable_after_game_end",
                    "error")}
                print("  ", json.dumps(summary, ensure_ascii=False), flush=True)
                resources = record.get("resources", {})
                for pid, entry in resources.items():
                    role = "launcher" if pid == record.get("launcher_pid") else "game"
                    print("   res pid=%s avgRSS=%.0fkB maxRSS=%.0fkB cpu=%.2fs load=%s"
                          % (pid, entry["rss_avg_kb"], entry["rss_max_kb"],
                             entry["cpu_total_s"], record.get("load_during")), flush=True)
    B.write_json(ROOT / "summary.json", {"records": records, "seconds": args.seconds,
                                         "candidates": {k: v["label"] for k, v in CANDIDATES.items()}})


if __name__ == "__main__":
    main()
