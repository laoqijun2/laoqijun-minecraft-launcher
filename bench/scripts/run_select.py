#!/usr/bin/env python3
"""Ticket 30: selection/window-preference restoration after the benchmark, on the real UIs.

Checks, on the maintained Home/CatalogDialog UI (bench driver) and the Quick candidate:
  * restart restores the last instance, account and window preference;
  * switching the instance through the real combo triggers its own check and persists;
  * changing the window preference through the real combo persists across restart;
  * a late background manifest refresh (held 6 s by the fixture server) does not
    overwrite the instance the player just chose.

The production local-launcher shares the same Home class and data files; its
restore timing/report is covered by run_startup.py.
"""
import json
import os
import shutil
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT / os.environ.get("BENCH_SELECT_SUBDIR", "select")
CANDIDATES = {
    "widgets-bench": {"label": "Qt Widgets bench driver (maintained Home)", "app": B.WIDGETS_APP,
                      "env": {}, "data": "widgets-bench"},
    "quick-sw": {"label": "Qt Quick candidate (software backend)", "app": B.QUICK_APP,
                 "env": {"QT_QUICK_BACKEND": "software"}, "data": "quick-sw"},
}


def click_role(desktop, app, role, pause=0.05):
    x, y = app.point(role)
    desktop.click(x, y)
    time.sleep(pause)


def choose_popup_item(desktop, app, role, item_index, item_count, timeout=0.6):
    """Open a combo, click the target item in its popup (or use the keyboard fallback)."""
    x, y = app.point(role)
    before_ids = {w["id"] for w in desktop.windows(viewable_only=True)}
    desktop.click(x, y)
    popup = None
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for w in desktop.windows(viewable_only=True):
            if w["id"] in before_ids:
                continue
            if "本地游戏" in w["name"] or "浏览官方版本" in w["name"]:
                continue
            if w["width"] >= 60 and w["height"] >= 30:
                popup = w
                break
        if popup:
            break
        time.sleep(0.01)
    if popup is not None:
        item_y = popup["y"] + popup["height"] * ((item_index + 0.5) / float(item_count))
        desktop.click(popup["x"] + popup["width"] / 2.0, item_y)
        return "popup-click"
    current = item_index
    # Keyboard fallback for the in-window Quick Controls popup: select by index.
    desktop.key("Home")
    for _ in range(item_index):
        desktop.key("Down")
    desktop.key("Return")
    return "keyboard"


def run_candidate(candidate, fixture_dir, port, base_url):
    spec = CANDIDATES[candidate]
    run_dir = ROOT / "runs" / candidate
    if run_dir.exists():
        shutil.rmtree(run_dir)
    home = run_dir / "home"
    data = run_dir / "data"
    cache = run_dir / "cache"
    for path in (home, data, cache):
        path.mkdir(parents=True, exist_ok=True)
    B.seed_data(data, home, selected_instance="survival", selected_account="Steve",
                window_preference="keep")
    env = B.make_env(home, data, cache, spec["env"])
    result = {"candidate": candidate, "label": spec["label"], "at": B.now_iso(),
              "checks": {}, "load": list(B.loadavg())}
    checks = result["checks"]

    with B.FixtureServer(fixture_dir, port, manifest_delay_ms=6000,
                         name="%s-select" % candidate):
        desktop = B.Desktop()
        try:
            # ---- first run: restored selection, switch instance, change preference ----
            app = B.App([spec["app"], "--measure-restore", "--bench-coords", "--fixture", base_url],
                        env, run_dir / "first.log", name=candidate)
            try:
                app.wait_restore(timeout=90)
                app.wait_state(lambda s: s.get("launchEnabled"), timeout=20, desc="home ready")
                state = dict(app.state)
                checks["restore_instance"] = state.get("selectedInstance") == "survival"
                checks["restore_account"] = state.get("selectedAccount") == B.offline_uuid("Steve")
                checks["restore_preference"] = state.get("windowPreference") == 0
                checks["restore_ready"] = bool(app.restore and app.restore.get("ready"))
                checks["restore_version"] = app.restore.get("version") if app.restore else None
                checks["game_path_restored"] = (state.get("gamePath") or "").endswith(
                    "versions/1.20.1")

                # Switch instance through the real combo while the 6 s manifest refresh is
                # still in flight; the late refresh must not overwrite this choice.
                mode = choose_popup_item(desktop, app, "instanceRegion", 1, 3)
                result["instance_switch_mode"] = mode
                app.wait_state(lambda s: s.get("selectedInstance") == "creative", timeout=3,
                               desc="instance switched to creative")
                checks["switch_changed"] = True
                # Let the automatic check for the new instance finish.
                app.wait_state(lambda s: s.get("badge") == "文件检查通过"
                               and s.get("launchEnabled"), timeout=40, desc="auto check ready")
                checks["switch_auto_check_ready"] = True
                # Wait until the slow background manifest refresh must have completed.
                time.sleep(5.5)
                state = dict(app.state)
                checks["late_refresh_kept_instance"] = state.get("selectedInstance") == "creative"
                checks["late_refresh_kept_ready"] = (state.get("badge") == "文件检查通过"
                                                      and state.get("launchEnabled"))
                checks["late_refresh_kept_game_path"] = (state.get("gamePath") or "").endswith(
                    "versions/1.20.1")
                result["state_after_late_refresh"] = state

                # Change the window preference through the real combo (index 1 = hide).
                pref_mode = choose_popup_item(desktop, app, "windowCombo", 1, 3)
                result["preference_switch_mode"] = pref_mode
                app.wait_state(lambda s: s.get("windowPreference") == 1, timeout=3,
                               desc="preference hide")
                pref = json.loads((data / "Local Launcher" / "window.json").read_text())
                checks["preference_written"] = pref.get("preference") == "hide-until-exit"
                desktop.close_window(desktop.find_window("本地游戏 · 启动前检查",
                                                         pid=app.proc.pid)["window"])
                try:
                    app.wait_exit(timeout=10)
                except Exception:
                    checks["first_run_exit"] = False
                result["first_exit_code"] = app.proc.poll()
            finally:
                app.stop()

            # ---- second run: everything restored from disk ----
            app = B.App([spec["app"], "--measure-restore", "--bench-coords", "--fixture", base_url],
                        env, run_dir / "second.log", name=candidate)
            try:
                app.wait_restore(timeout=90)
                app.wait_state(lambda s: s.get("launchEnabled"), timeout=25, desc="home ready again")
                state = dict(app.state)
                checks["restart_restored_instance"] = state.get("selectedInstance") == "creative"
                checks["restart_restored_preference"] = state.get("windowPreference") == 1
                checks["restart_restored_account"] = state.get("selectedAccount") == B.offline_uuid("Steve")
                checks["restart_ready"] = bool(app.restore and app.restore.get("ready"))
                result["state_after_restart"] = state
                # restore the preference to keep so the seeded data stays reusable
                desktop.close_window(desktop.find_window("本地游戏 · 启动前检查",
                                                         pid=app.proc.pid)["window"])
                try:
                    app.wait_exit(timeout=10)
                except Exception:
                    pass
            finally:
                app.stop()
        except Exception as error:  # noqa: BLE001
            result["error"] = repr(error)
            for target in (app,) if app else ():
                try:
                    result["state_at_error"] = dict(target.state)
                except Exception:
                    pass
        finally:
            desktop.close()
    result["all_ok"] = all(checks.values()) and "error" not in result
    return result


def main():
    ROOT.mkdir(parents=True, exist_ok=True)
    fixture_dir = ROOT / "fixture"
    if fixture_dir.exists():
        shutil.rmtree(fixture_dir)
    fixture_dir.mkdir(parents=True)
    port = B.free_port()
    meta = B.build_fixture(str(fixture_dir), port, asset_count=8, asset_size=4096)
    base_url = "http://127.0.0.1:%d" % port
    records = []
    raw_path = ROOT / "raw.jsonl"
    if raw_path.exists():
        raw_path.unlink()
    with B.Xvfb():
        for candidate in CANDIDATES:
            record = run_candidate(candidate, fixture_dir, port, base_url)
            records.append(record)
            B.append_jsonl(raw_path, record)
            print(candidate, "all_ok=", record.get("all_ok"),
                  json.dumps(record.get("checks"), ensure_ascii=False),
                  "error=", record.get("error"), flush=True)
    B.write_json(ROOT / "summary.json", {"fixture": meta, "records": records})


if __name__ == "__main__":
    main()
