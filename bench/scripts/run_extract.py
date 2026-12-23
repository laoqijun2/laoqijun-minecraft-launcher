#!/usr/bin/env python3
"""Ticket 30: input feedback while native libraries are extracted during launch.

The maintained launcher extracts native-library ZIPs synchronously in
GameLauncher::start (on the GUI thread) before spawning Java. This script builds a
read-only copy-on-symlink 1.20.1 layout that adds one large natives archive
(200 entries x 128 KiB, ~26 MiB) and compares it with the normal 1.20.1 layout:

  * launch click -> first visible UI change (launch prep, including extraction)
  * a real click on the "安装"/"浏览版本" button injected 30 ms after the launch
    click, while extraction blocks the GUI thread -> time until the catalog window
    appears (the input queued behind extraction)

Both candidates call the same src/launch.cpp + src/zip.cpp extraction path, so this
measures the shared blocking cost and whether either UI can avoid the stall (it can't).
"""
import argparse
import hashlib
import json
import os
import shutil
import signal
import sys
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT / "extract"
CANDIDATES = {
    "widgets": {"label": "Qt Widgets (production local-launcher)", "app": B.PROD_APP,
                "env": {}, "bench": False},
    "quick-sw": {"label": "Qt Quick candidate (software backend)", "app": B.QUICK_APP,
                 "env": {"QT_QUICK_BACKEND": "software"}, "bench": True},
}


def build_extract_game():
    game = ROOT / "extract-game"
    if game.exists():
        shutil.rmtree(game)
    (game / "versions" / "extract-1.20.1").mkdir(parents=True)
    os.symlink(str(B.REAL_GAME / "assets"), str(game / "assets"))
    (game / "libraries").mkdir(parents=True)
    for entry in sorted(os.listdir(B.REAL_GAME / "libraries")):
        os.symlink(str(B.REAL_GAME / "libraries" / entry), str(game / "libraries" / entry))

    big_dir = game / "libraries" / "bench" / "big-natives" / "1.0"
    big_dir.mkdir(parents=True)
    big_path = big_dir / "big-natives-1.0-natives-linux.jar"
    with zipfile.ZipFile(big_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for index in range(200):
            info = zipfile.ZipInfo("bench/big-%03d.dat" % index,
                                   date_time=(2026, 12, 22, 0, 0, 0))
            archive.writestr(info, B.random.Random(9000 + index).randbytes(128 * 1024))
    big_size = big_path.stat().st_size
    big_sha1 = hashlib.sha1(big_path.read_bytes()).hexdigest()

    version = json.loads((B.REAL_VERSION / "1.20.1.json").read_text())
    version["id"] = "extract-1.20.1"
    version["libraries"].append({
        "name": "bench:big-natives:1.0:natives-linux",
        "downloads": {"artifact": {
            "path": "bench/big-natives/1.0/big-natives-1.0-natives-linux.jar",
            "url": "http://127.0.0.1:1/unused-big-natives.jar",
            "sha1": big_sha1, "size": big_size}},
        "rules": [{"action": "allow", "os": {"name": "linux"}}],
    })
    version_dir = game / "versions" / "extract-1.20.1"
    (version_dir / "extract-1.20.1.json").write_text(json.dumps(version))
    os.symlink(str(B.REAL_VERSION / "1.20.1.jar"), str(version_dir / "extract-1.20.1.jar"))
    return game, big_size


def run_trial(candidate, profile, trial, game):
    spec = CANDIDATES[candidate]
    trial_dir = ROOT / "runs" / ("%s-%s-%02d" % (candidate, profile, trial))
    if trial_dir.exists():
        shutil.rmtree(trial_dir)
    home = trial_dir / "home"
    data = trial_dir / "data"
    cache = trial_dir / "cache"
    for path in (home, data, cache):
        path.mkdir(parents=True, exist_ok=True)
    if profile == "big-natives":
        version_dir = game / "versions" / "extract-1.20.1"
        game_root = game
    else:
        version_dir = B.REAL_VERSION
        game_root = B.REAL_GAME
    B.seed_data(data, home, instances=[{"id": "extract", "name": "解压负载"}],
                selected_instance="extract", version_directory=version_dir, game_root=game_root)
    env = B.make_env(home, data, cache, spec["env"])
    result = {"candidate": candidate, "profile": profile, "trial": trial,
              "at": B.now_iso(), "load_start": list(B.loadavg())}
    desktop = None
    app = None
    game_pid = None
    with B.Xvfb():
        desktop = B.Desktop()
        try:
            app = B.App([spec["app"], "--measure-restore"] + (["--bench-coords"] if spec["bench"] else []),
                        env, trial_dir / "launcher.log", name=candidate)
            app.wait_restore(timeout=90)
            if spec["bench"]:
                app.wait_state(lambda s: s.get("launchEnabled"), timeout=20, desc="home ready")
            result["ready_ms"] = app.restore["ms"]
            win = desktop.find_window("本地游戏 · 启动前检查", pid=app.proc.pid)
            if win is None:
                raise RuntimeError("launcher window not found")
            if spec["bench"]:
                lx, ly = app.point("launchButton")
                ox, oy = app.point("openCatalog")
                title_region = app.rect("titleRegion")
            else:
                lx = win["x"] + win["width"] - 34 - 66
                ly = win["y"] + win["height"] - 26 - 23
                ox, oy = win["x"] + 696, win["y"] + 40
                title_region = [64, 144, 776, 41]
            before = desktop.region_hash(title_region)
            t_launch = time.monotonic()
            desktop.click(lx, ly)
            # Inject a real click on the "安装"/"浏览版本" button while launch prep is
            # still running (native extraction blocks the GUI thread synchronously).
            time.sleep(0.03)
            desktop.root.warp_pointer(int(ox), int(oy))
            desktop.display.sync()
            t_inject = time.monotonic()
            from Xlib import X
            from Xlib.ext import xtest
            xtest.fake_input(desktop.display, X.ButtonPress, 1)
            desktop.display.sync()
            xtest.fake_input(desktop.display, X.ButtonRelease, 1)
            desktop.display.sync()

            ui_at = None
            catalog_at = None
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline:
                if ui_at is None and desktop.region_hash(title_region) != before:
                    ui_at = time.monotonic()
                if catalog_at is None:
                    for info in desktop.windows(viewable_only=True):
                        if "浏览官方版本" in info["name"]:
                            catalog_at = time.monotonic()
                            break
                if ui_at is not None and catalog_at is not None:
                    break
                time.sleep(0.004)
            result["launch_click_to_ui_ms"] = None if ui_at is None else round((ui_at - t_launch) * 1000, 1)
            result["inject_at_ms"] = round((t_inject - t_launch) * 1000, 1)
            result["inject_to_catalog_ms"] = None if catalog_at is None else round((catalog_at - t_inject) * 1000, 1)
            result["catalog_appeared"] = catalog_at is not None
            result["load_end"] = list(B.loadavg())
            # Close the game window gracefully first (SIGKILLing a GL client can crash the
            # unpacked Xvfb 26.1.0), then make sure the child is gone, then stop the launcher.
            win = None
            for info in desktop.windows(viewable_only=False):
                if "Minecraft" in info["name"] and info["pid"] != app.proc.pid:
                    win = info
                    break
            if win is not None:
                desktop.close_window(win["window"])
                time.sleep(0.6)
            for pid in B.child_pids(app.proc.pid):
                game_pid = pid
                try:
                    os.kill(pid, signal.SIGTERM)
                except Exception:
                    pass
            time.sleep(0.5)
            for pid in B.child_pids(app.proc.pid):
                try:
                    os.kill(pid, signal.SIGKILL)
                except Exception:
                    pass
            time.sleep(0.3)
        except Exception as error:  # noqa: BLE001
            result["error"] = repr(error)
            if app is not None:
                with app.lock:
                    result["state_at_error"] = dict(app.state)
        finally:
            if game_pid and B.pid_alive(game_pid):
                try:
                    os.kill(game_pid, signal.SIGKILL)
                except Exception:
                    pass
            if app is not None:
                app.stop()
            if desktop is not None:
                desktop.close()
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--candidates", default="widgets,quick-sw")
    parser.add_argument("--profiles", default="normal,big-natives")
    parser.add_argument("--trials", type=int, default=2)
    args = parser.parse_args()
    ROOT.mkdir(parents=True, exist_ok=True)
    raw_path = ROOT / "raw.jsonl"
    if raw_path.exists():
        raw_path.unlink()
    game, big_size = build_extract_game()
    print("extraction fixture: big natives jar %d bytes (200 x 128 KiB entries)" % big_size, flush=True)
    candidates = [c.strip() for c in args.candidates.split(",") if c.strip()]
    profiles = [p.strip() for p in args.profiles.split(",") if p.strip()]
    records = []
    for trial in range(args.trials):
        for profile in profiles:
            order = candidates[trial % len(candidates):] + candidates[:trial % len(candidates)]
            for candidate in order:
                record = run_trial(candidate, profile, trial, game)
                records.append(record)
                B.append_jsonl(raw_path, record)
                print("%-9s %-11s trial %d: launch_to_ui=%s ms inject=%s ms -> catalog=%s ms catalog=%s error=%s load=%.2f"
                      % (candidate, profile, trial, record.get("launch_click_to_ui_ms"),
                         record.get("inject_at_ms"), record.get("inject_to_catalog_ms"),
                         record.get("catalog_appeared"), record.get("error"), B.loadavg()[0]), flush=True)
    summary = {}
    for candidate in candidates:
        for profile in profiles:
            rows = [r for r in records if r["candidate"] == candidate and r["profile"] == profile
                    and not r.get("error")]
            if not rows:
                continue
            summary.setdefault(candidate, {})[profile] = {
                "launch_click_to_ui_ms": B.stats([r["launch_click_to_ui_ms"] for r in rows
                                                  if r.get("launch_click_to_ui_ms") is not None]),
                "inject_to_catalog_ms": B.stats([r["inject_to_catalog_ms"] for r in rows
                                                 if r.get("inject_to_catalog_ms") is not None]),
                "load": [round(r["load_start"][0], 2) for r in rows],
            }
    B.write_json(ROOT / "summary.json", {"big_natives_bytes": big_size, "summary": summary,
                                         "records": records})


if __name__ == "__main__":
    main()
