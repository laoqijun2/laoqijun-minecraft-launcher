#!/usr/bin/env python3
"""Ticket 30: UI feedback while the launcher downloads and validates a game install.

Both candidates run the real install pipeline (version/index fetch, 2000 asset
downloads, SHA1 validation through src/download + src/install) against a throttled
local HTTP fixture while XTest injects real wheel scrolls, a version-row click, a
check-button click and an instance switch into the actual UI. Feedback latency is
measured end-to-end: input event -> first changed pixels in the affected region.
Launcher RSS/CPU are sampled separately from the fixture server process.
"""
import argparse
import json
import os
import shutil
import statistics
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT / "interaction"
RATE_BYTES = 12 * 1024 * 1024
CANDIDATES = {
    "widgets": {"label": "Qt Widgets bench driver (maintained Home + CatalogDialog)",
                "app": B.WIDGETS_APP, "env": {}},
    "quick-sw": {"label": "Qt Quick candidate (software backend)",
                 "app": B.QUICK_APP, "env": {"QT_QUICK_BACKEND": "software"}},
    "quick-gl": {"label": "Qt Quick candidate (default RHI/OpenGL)",
                 "app": B.QUICK_APP, "env": {}},
}


def region_of(app, role):
    value = app.target_value(role)
    if not value:
        return None
    if len(value) == 4:
        return value
    return None


def click_role(desktop, app, role, pause=0.03):
    x, y = app.point(role)
    desktop.click(x, y)
    time.sleep(pause)
    return x, y


def measure_interaction(desktop, app, action, watch_role, timeout=1.2):
    """Run one injected input and return latency to the first visible change."""
    watch = region_of(app, watch_role)
    if watch is None:
        return {"action": action, "latency_ms": None, "error": "missing watch region %s" % watch_role}
    if action in ("scroll", "row-click", "check-click"):
        x, y = app.point("listRegion" if action in ("scroll", "row-click")
                         else "checkButton")
    before = desktop.region_hash(watch)
    with app.lock:
        state_before = dict(app.state)
    desktop.root.warp_pointer(int(x), int(y))
    desktop.display.sync()
    time.sleep(0.02)
    pointer = desktop.root.query_pointer()
    pointer_name = (desktop._window_name(desktop.display.create_resource_object(
        "window", pointer.child.id)) if pointer.child else "")
    started = time.monotonic()
    if action == "scroll":
        desktop.wheel(x, y, clicks=4, direction="down")
    elif action == "row-click":
        desktop.click(x, y)
    elif action == "check-click":
        desktop.click(x, y)
    else:
        raise ValueError(action)
    latency = desktop.wait_region_change(watch, before, timeout=timeout)
    record = {"action": action, "watch": watch,
              "latency_ms": None if latency is None else round(latency * 1000, 1),
              "timeout": latency is None, "pointer": pointer_name,
              "at": started}
    if action == "row-click":
        time.sleep(0.15)
        with app.lock:
            state_after = dict(app.state)
        record["selected_before"] = state_before.get("selectedVersion")
        record["selected_after"] = state_after.get("selectedVersion")
        record["selected_changed"] = record["selected_before"] != record["selected_after"]
        record["preview_loaded_after"] = state_after.get("previewLoaded")
    return record


def switch_instance(desktop, app):
    """Open the instance combo, choose the next instance with a real popup click, measure feedback."""
    x, y = app.point("instanceRegion")
    with app.lock:
        state_before = dict(app.state)
    before_selected = state_before.get("selectedInstance")
    order = ["survival", "creative", "redstone"]
    current_index = order.index(before_selected) if before_selected in order else 0
    target_index = (current_index + 1) % len(order)
    next_instance = order[target_index]
    watch = region_of(app, "instanceRegion")
    before = desktop.region_hash(watch)
    before_ids = {w["id"] for w in desktop.windows(viewable_only=True)}
    started = time.monotonic()
    desktop.click(x, y)
    popup = None
    deadline = time.monotonic() + 0.5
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
    open_ms = round((time.monotonic() - started) * 1000, 1)
    if popup is None:
        # Fallback: keyboard navigation in the popup.
        debug_windows = [(w["id"], w["name"], w["x"], w["y"], w["width"], w["height"])
                         for w in desktop.windows(viewable_only=True)]
        pointer = desktop.root.query_pointer()
        debug_pointer = [pointer.root_x, pointer.root_y,
                         desktop._window_name(desktop.display.create_resource_object(
                             "window", pointer.child.id)) if pointer.child else ""]
        # The popup is inside the window (Quick Controls) rather than a separate X
        # window: navigate from the current entry to the target entry with the keyboard.
        steps = target_index - current_index
        key = "Down" if steps > 0 else "Up"
        for _ in range(abs(steps)):
            desktop.key(key)
        desktop.key("Return")
        latency = desktop.wait_region_change(watch, before, timeout=1.5)
        t_commit = time.monotonic()
        popup_info = None
    else:
        debug_windows = None
        debug_pointer = None
        # All three instances are visible in the popup; click the target row.
        popup_info = [popup["x"], popup["y"], popup["width"], popup["height"]]
        item_y = popup["y"] + popup["height"] * ((target_index + 0.5) / float(len(order)))
        desktop.click(popup["x"] + popup["width"] / 2.0, item_y)
        t_commit = time.monotonic()
        latency = desktop.wait_region_change(watch, before, timeout=1.5)
    try:
        app.wait_state(lambda s: s.get("selectedInstance") == next_instance, timeout=2.0,
                       desc="instance switch to %s" % next_instance)
        changed = True
    except TimeoutError:
        changed = False
    with app.lock:
        after_selected = dict(app.state).get("selectedInstance")
    return {"action": "instance-switch", "watch": watch,
            "open_ms": open_ms,
            "commit_ms": round((t_commit - started) * 1000, 1),
            "commit_to_feedback_ms": None if latency is None else round(latency * 1000, 1),
            "timeout": latency is None,
            "popup": popup_info,
            "debug_windows": debug_windows,
            "debug_pointer": debug_pointer,
            "expected": next_instance,
            "before": before_selected, "after": after_selected,
            "changed": changed,
            "at": time.monotonic()}


def run_trial(candidate, trial, fixture_dir, port, base_url):
    spec = CANDIDATES[candidate]
    trial_dir = ROOT / "runs" / candidate / ("trial-%02d" % trial)
    if trial_dir.exists():
        shutil.rmtree(trial_dir)
    home = trial_dir / "home"
    data = trial_dir / "data"
    cache = trial_dir / "cache"
    managed = trial_dir / "managed-game"
    for path in (home, data, cache, managed):
        path.mkdir(parents=True, exist_ok=True)
    B.seed_data(data, home)
    env = B.make_env(home, data, cache, {
        **spec["env"],
        "BENCH_GAME_ROOT": str(managed),
        "BENCH_REUSE_ROOT": str(B.REAL_GAME),
        "BENCH_JAVA_ROOT": str(B.REAL_TEST / "java"),
        "BENCH_SYSTEM_JAVA": str(B.REAL_JAVA),
    })
    server = B.FixtureServer(fixture_dir, port, rate_bytes=RATE_BYTES,
                             name="%s-trial%02d" % (candidate, trial))
    log_path = trial_dir / "launcher.log"
    result = {"candidate": candidate, "trial": trial, "at": B.now_iso(), "load_start": list(B.loadavg())}
    with server:
        app = B.App([spec["app"], "--measure-restore", "--bench-coords",
                     "--fixture", base_url], env, log_path, name=candidate)
        try:
            app.wait_restore(timeout=40)
            app.wait_state(lambda s: s.get("launchEnabled"), timeout=10, desc="ready home")
            result["paint_ms"] = app.paint_ms
            result["ready_ms"] = app.restore["ms"]

            # 1. Open the catalog window and select the target version.
            click_role(desktop, app, "openCatalog", pause=0.15)
            app.wait_state(lambda s: s.get("catalogOpen") and s.get("catalogCount", 0) > 100,
                           timeout=15, desc="catalog loaded")
            app.wait_target("versionRow", timeout=15)
            result["catalog_count"] = app.state.get("catalogCount")
            # Select the target version row (first row of the 600-version list).
            click_role(desktop, app, "versionRow", pause=0.1)
            app.wait_state(lambda s: s.get("selectedVersion") == "bench-1.0"
                           and s.get("previewLoaded") and s.get("installEnabled"),
                           timeout=15, desc="preview loaded")
            app.wait_target("installButton", timeout=10)

            # 2. Start the install through the real confirm flow.
            click_role(desktop, app, "installButton", pause=0.1)
            app.wait_target("confirmInstall", timeout=8)
            click_role(desktop, app, "confirmInstall", pause=0.05)
            app.wait_state(lambda s: s.get("installing"), timeout=10, desc="install started")
            t_install_start = time.monotonic()
            # Wait until the fixture is really serving downloads.
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                if len(server.requests()) >= 8:
                    break
                time.sleep(0.02)
            result["t_install_start"] = t_install_start

            sampler = B.ProcSampler([app.proc.pid], interval=0.02)
            sampler.start()
            interactions = []
            rounds = 0
            while rounds < 3:
                rounds += 1
                # Xvfb has no window manager: raise the window a user would click in.
                # Both candidates use the same layout: catalog 1020x680, home 898x936/606,
                # both mapped at (0,0); the front window receives the XTest input.
                desktop.raise_window("浏览官方版本")
                time.sleep(0.08)
                # Scroll the long version list while downloading/validating.
                interactions.append(measure_interaction(desktop, app, "scroll", "listRegion"))
                # Give an animated/kinetic list time to settle before clicking a row.
                time.sleep(0.35)
                # Click a visible row in the list; preview text must react.
                interactions.append(measure_interaction(desktop, app, "row-click", "previewRegion"))
                time.sleep(0.12)
                desktop.raise_window("本地游戏")
                time.sleep(0.08)
                # Switch instance through the real combo while downloading. Automatic
                # checks do not lock the form; only a manual check does, so the manual
                # re-check click is measured once after the switch rounds.
                interactions.append(switch_instance(desktop, app))
                time.sleep(0.12)
                if (app.state or {}).get("installing") is False:
                    break
            # One real click on the Home "重新检查" button while the install is (expected
            # to be) still running; manual check feedback is its title change.
            desktop.raise_window("本地游戏")
            time.sleep(0.08)
            interactions.append(measure_interaction(desktop, app, "check-click", "titleRegion"))
            result["interactions"] = interactions
            result["rounds"] = rounds

            # 3. Let the install finish and record its duration and resource peaks.
            try:
                app.wait_state(lambda s: not s.get("installing") and
                               ("已安装" in (s.get("installStatus") or "") or
                                "失败" in (s.get("installStatus") or "")),
                               timeout=60, desc="install finished")
            except TimeoutError as error:
                result["install_error"] = str(error)
            t_done = time.monotonic()
            sampler.finish()
            result["install_ms"] = round((t_done - t_install_start) * 1000, 1)
            result["final_state"] = dict(app.state)
            result["launcher_resources"] = sampler.summary(app.proc.pid)
            records = server.requests()
            asset_records = [r for r in records if r["path"].startswith("/assets/")]
            result["server"] = {
                "requests": len(records),
                "asset_requests": len(asset_records),
                "bytes": sum(r["bytes"] for r in records),
                "first_request": min(r["t_start"] for r in records) if records else None,
                "last_end": max(r["t_end"] for r in records) if records else None,
                "download_span_ms": round((max(r["t_end"] for r in records) -
                                           min(r["t_start"] for r in records)) * 1000, 1) if records else None,
            }
            result["managed_files"] = sum(1 for p in managed.rglob("*") if p.is_file())
            result["load_end"] = list(B.loadavg())
        except Exception as error:  # noqa: BLE001 - record failed trial and continue
            result["error"] = repr(error)
            try:
                with app.lock:
                    result["state_at_error"] = dict(app.state)
                result["log_tail"] = app.raw_lines[-20:]
            except Exception:
                pass
        finally:
            app.stop()
    return result


desktop = None


def main():
    global desktop
    parser = argparse.ArgumentParser()
    parser.add_argument("--candidates", default="widgets,quick-sw")
    parser.add_argument("--trials", type=int, default=2)
    parser.add_argument("--assets", type=int, default=2000)
    parser.add_argument("--asset-size", type=int, default=49152)
    parser.add_argument("--rate-mb", type=float, default=12.0)
    args = parser.parse_args()
    global RATE_BYTES
    RATE_BYTES = int(args.rate_mb * 1024 * 1024)

    ROOT.mkdir(parents=True, exist_ok=True)
    raw_path = ROOT / "raw.jsonl"
    if raw_path.exists():
        raw_path.unlink()
    fixture_dir = ROOT / "fixture"
    if (fixture_dir / "fixture.json").exists():
        shutil.rmtree(fixture_dir)
    port = B.free_port()
    fixture_meta = B.build_fixture(str(fixture_dir), port, args.assets, args.asset_size)
    base_url = "http://127.0.0.1:%d" % port
    print("fixture: %d assets x %d bytes, %d libraries, ~%.1f MB, server rate %.1f MB/s, port %d"
          % (args.assets, args.asset_size, fixture_meta["libraryCount"],
             fixture_meta["downloadBytes"] / (1024 * 1024), args.rate_mb, port), flush=True)

    records = []
    candidates = [c.strip() for c in args.candidates.split(",") if c.strip()]
    with B.Xvfb():
        desktop = B.Desktop()
        try:
            for trial in range(args.trials):
                order = candidates[trial % len(candidates):] + candidates[:trial % len(candidates)]
                for candidate in order:
                    record = run_trial(candidate, trial, fixture_dir, port, base_url)
                    records.append(record)
                    B.append_jsonl(raw_path, record)
                    latencies = [i.get("latency_ms") for i in record.get("interactions", [])
                                 if i.get("action") != "instance-switch"]
                    switch = [i for i in record.get("interactions", []) if i.get("action") == "instance-switch"]
                    print("%-9s trial %d: install=%s ms, errors=%s, interactions=%d, "
                          "latency_med=%s, switch_ok=%s, rss_max=%s kB, cpu=%s s"
                          % (candidate, trial, record.get("install_ms"), record.get("error"),
                             len(record.get("interactions", [])),
                             B.stats([v for v in latencies if v is not None]).get("median"),
                             all(i.get("changed") for i in switch),
                             list(record.get("launcher_resources", {}).values())[0].get("rss_max_kb")
                             if record.get("launcher_resources") else None,
                             list(record.get("launcher_resources", {}).values())[0].get("cpu_total_s")
                             if record.get("launcher_resources") else None), flush=True)
        finally:
            desktop.close()

    summary = {}
    for candidate in candidates:
        rows = [r for r in records if r["candidate"] == candidate and "error" not in r]
        if not rows:
            continue
        all_interactions = [i for r in rows for i in r["interactions"]]
        by_action = {}
        for action in ("scroll", "row-click", "check-click"):
            values = [i["latency_ms"] for i in all_interactions
                      if i["action"] == action and i["latency_ms"] is not None]
            _by = B.stats(values)
            _by["timeouts"] = sum(1 for i in all_interactions
                                  if i["action"] == action and i["latency_ms"] is None)
            by_action[action] = _by
        switches = [i for i in all_interactions if i["action"] == "instance-switch"]
        resources = [list(r["launcher_resources"].values())[0] for r in rows if r.get("launcher_resources")]
        summary[candidate] = {
            "label": CANDIDATES[candidate]["label"],
            "trials": len(rows),
            "install_ms": B.stats([r["install_ms"] for r in rows if r.get("install_ms")]),
            "by_action_ms": by_action,
            "instance_switch": {
                "n": len(switches),
                "all_changed": all(i["changed"] for i in switches),
                "open_ms_med": B.stats([i["open_ms"] for i in switches]).get("median"),
                "commit_to_feedback_ms": B.stats([i["commit_to_feedback_ms"] for i in switches
                                                  if i["commit_to_feedback_ms"] is not None]),
            },
            "launcher_rss_max_kb": max(r["rss_max_kb"] for r in resources) if resources else None,
            "launcher_rss_avg_kb": round(statistics.mean([r["rss_avg_kb"] for r in resources]), 1) if resources else None,
            "launcher_cpu_s": B.stats([r["cpu_total_s"] for r in resources]),
            "server_download_span_ms": B.stats([r["server"]["download_span_ms"] for r in rows
                                               if r["server"].get("download_span_ms")]),
            "load_start": [r["load_start"][0] for r in rows],
        }
    B.write_json(ROOT / "summary.json", {
        "fixture": fixture_meta, "rate_mb": args.rate_mb,
        "candidates": {k: v["label"] for k, v in CANDIDATES.items()},
        "summary": summary, "records": records})


if __name__ == "__main__":
    main()
