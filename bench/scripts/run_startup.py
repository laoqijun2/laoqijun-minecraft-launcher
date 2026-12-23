#!/usr/bin/env python3
"""Ticket 30: cold/warm/restore startup + background-refresh non-blocking measurements.

Runs real release binaries on Xvfb :85 with isolated HOME/XDG dirs. Widgets runs the
production local-launcher; Quick runs the minimal equivalent bench-quick candidate in
its default RHI (OpenGL on llvmpipe) and software-backend configurations. Runs are
paired/interleaved round by round and every sample records load average before/after.
"""
import json
import os
import shutil
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT / os.environ.get("BENCH_STARTUP_SUBDIR", "startup")
ROUNDS = {"cold": 5, "warm": 6, "restore": 3}
SLOW_ROUNDS = 2

CANDIDATES = {
    "widgets": {"label": "Qt Widgets (production local-launcher)",
                "app": B.PROD_APP, "env": {}, "bench": False, "data": "widgets"},
    "quick-gl": {"label": "Qt Quick (default RHI/OpenGL)",
                 "app": B.QUICK_APP, "env": {}, "bench": True, "data": "quick-gl"},
    "quick-sw": {"label": "Qt Quick (software backend)",
                 "app": B.QUICK_APP, "env": {"QT_QUICK_BACKEND": "software"},
                 "bench": True, "data": "quick-sw"},
    "widgets-bench": {"label": "Qt Widgets bench driver (Home/CatalogDialog)",
                      "app": B.WIDGETS_APP, "env": {}, "bench": True, "data": "widgets"},
}


def candidate_env(name):
    spec = CANDIDATES[name]
    return spec, spec["app"], spec["env"]


def prepare_warm_dirs(name, seed=True):
    home = ROOT / "data" / "warm" / CANDIDATES[name]["data"] / "home"
    data = ROOT / "data" / "warm" / CANDIDATES[name]["data"] / "data"
    cache = ROOT / "data" / "warm" / CANDIDATES[name]["data"] / "cache"
    if not (data / "Local Launcher" / "instances.json").exists():
        for path in (home, data, cache):
            path.mkdir(parents=True, exist_ok=True)
        if seed:
            B.seed_data(data, home)
    for path in (home, data, cache):
        path.mkdir(parents=True, exist_ok=True)
    return home, data, cache


def run_startup_measure(candidate, home, data, cache, extra_args=(), label="run"):
    spec = CANDIDATES[candidate]
    env = B.make_env(home, data, cache, spec["env"])
    log = ROOT / "logs" / ("%s-%s.log" % (candidate, label))
    load_before = B.loadavg()
    started = time.monotonic()
    app = B.App([spec["app"], "--measure-startup", *extra_args], env, log, name=candidate)
    exit_timeout = False
    try:
        app.wait(lambda a: a.paint_ms is not None, timeout=40, desc="first paint")
        try:
            app.wait_exit(timeout=8)
        except Exception:
            # A background manifest fetch may still be in flight under heavy load; the
            # paint measurement is already complete, so record and move on.
            exit_timeout = True
            app.kill()
        code = app.proc.returncode
        paint = app.paint_ms
    finally:
        app.stop()
    return {"paint_ms": paint, "exit_code": code, "exit_timeout": exit_timeout,
            "load_before": list(load_before), "load_after": list(B.loadavg()),
            "wall_ms": round((time.monotonic() - started) * 1000, 1)}


def run_restore_measure(candidate, home, data, cache, extra_args=(), label="restore", slow_ms=0):
    spec = CANDIDATES[candidate]
    env = B.make_env(home, data, cache, spec["env"])
    log = ROOT / "logs" / ("%s-%s.log" % (candidate, label))
    load_before = B.loadavg()
    app = B.App([spec["app"], "--measure-restore", *extra_args], env, log, name=candidate)
    try:
        app.wait(lambda a: a.paint_ms is not None, timeout=30, desc="first paint")
        app.wait(lambda a: a.restore is not None, timeout=40, desc="restore report")
        paint = app.paint_ms
        restore = dict(app.restore)
        state = None
        if slow_ms:
            # The manifest request is still in flight for slow_ms: the window must already be
            # ready and must not be rewritten by the late refresh result.
            time.sleep(max(0.0, slow_ms / 1000.0) + 0.6)
            with app.lock:
                state = dict(app.state)
            if app.proc.poll() is not None:
                raise RuntimeError("launcher exited while background refresh was in flight")
    finally:
        app.stop()
    return {"paint_ms": paint, "restore_ms": restore["ms"], "restore": restore,
            "state_after_refresh": state, "load_before": list(load_before),
            "load_after": list(B.loadavg())}


def main():
    ROOT.mkdir(parents=True, exist_ok=True)
    raw_path = ROOT / "raw.jsonl"
    if raw_path.exists():
        raw_path.unlink()
    records = []
    with B.Xvfb():
        # --- cold: empty HOME / data / cache every run (first launch after install) ---
        names = ["widgets", "quick-gl", "quick-sw"]
        for round_index in range(ROUNDS["cold"]):
            order = names[round_index % len(names):] + names[:round_index % len(names)]
            for candidate in order:
                home, data, cache = B.fresh_dirs(ROOT / "data" / "cold", "%s-%02d" % (candidate, round_index), seed=False)
                try:
                    record = run_startup_measure(candidate, home, data, cache, label="cold-%02d" % round_index)
                except Exception as error:  # noqa: BLE001
                    record = {"paint_ms": None, "error": repr(error)}
                record.update({"phase": "cold", "candidate": candidate, "round": round_index,
                               "at": B.now_iso()})
                records.append(record)
                B.append_jsonl(raw_path, record)
                print("cold %-9s %2d paint=%.2f ms load=%.2f" % (candidate, round_index, record["paint_ms"], record["load_before"][0]), flush=True)

        # --- warm: same seeded data dirs, warm QML cache (reopen) ---
        for candidate in names:
            home, data, cache = prepare_warm_dirs(candidate)
            # warm-up run, not counted: populates Qt/QML caches and page cache.
            run_startup_measure(candidate, home, data, cache, label="warmup")
        for round_index in range(ROUNDS["warm"]):
            order = names[round_index % len(names):] + names[:round_index % len(names)]
            for candidate in order:
                home, data, cache = prepare_warm_dirs(candidate)
                try:
                    record = run_startup_measure(candidate, home, data, cache, label="warm-%02d" % round_index)
                except Exception as error:  # noqa: BLE001
                    record = {"paint_ms": None, "error": repr(error)}
                record.update({"phase": "warm", "candidate": candidate, "round": round_index,
                               "at": B.now_iso()})
                records.append(record)
                B.append_jsonl(raw_path, record)
                print("warm %-9s %2d paint=%.2f ms load=%.2f" % (candidate, round_index, record["paint_ms"], record["load_before"][0]), flush=True)

        # --- restore: seeded instance, first paint + readiness report ---
        for round_index in range(ROUNDS["restore"]):
            order = names[round_index % len(names):] + names[:round_index % len(names)]
            for candidate in order:
                home, data, cache = prepare_warm_dirs(candidate)
                try:
                    record = run_restore_measure(candidate, home, data, cache, label="restore-%02d" % round_index)
                except Exception as error:  # noqa: BLE001
                    record = {"paint_ms": None, "restore_ms": None, "restore": {}, "error": repr(error)}
                record.update({"phase": "restore", "candidate": candidate, "round": round_index,
                               "at": B.now_iso()})
                records.append(record)
                B.append_jsonl(raw_path, record)
                print("restore %-9s %2d paint=%.2f ready=%.2f ms load=%.2f" % (
                    candidate, round_index, record["paint_ms"], record["restore_ms"], record["load_before"][0]), flush=True)

        # --- background refresh in flight must not block or rewrite a ready instance ---
        # Bench drivers accept --fixture; the local server can hold the manifest for 4 s.
        port = B.free_port()
        fixture_dir = ROOT / "fixture"
        fixture_dir.mkdir(parents=True, exist_ok=True)
        fixture_meta = B.build_fixture(str(fixture_dir), port, asset_count=8, asset_size=4096)
        slow_candidates = ["widgets-bench", "quick-sw"]
        for condition, delay_ms, runs in (("refresh-fast", 0, 1), ("refresh-slow", 4000, SLOW_ROUNDS)):
            with B.FixtureServer(fixture_dir, port, manifest_delay_ms=delay_ms, name=condition) as server:
                for round_index in range(runs):
                    for candidate in slow_candidates:
                        home, data, cache = prepare_warm_dirs(candidate)
                        try:
                            record = run_restore_measure(
                                candidate, home, data, cache,
                                extra_args=["--fixture", "http://127.0.0.1:%d" % port,
                                            "--bench-coords"],
                                label="%s-%02d" % (condition, round_index), slow_ms=delay_ms)
                        except Exception as error:  # noqa: BLE001
                            record = {"paint_ms": None, "restore_ms": None, "restore": {},
                                      "state_after_refresh": None, "error": repr(error)}
                        record.update({"phase": condition, "candidate": candidate,
                                       "round": round_index, "manifest_delay_ms": delay_ms,
                                       "fixture": fixture_meta["version"], "at": B.now_iso()})
                        records.append(record)
                        B.append_jsonl(raw_path, record)
                        print("%s %-13s %2d paint=%.2f ready=%.2f ms load=%.2f state=%s" % (
                            condition, candidate, round_index, record["paint_ms"],
                            record["restore_ms"], record["load_before"][0],
                            json.dumps(record["state_after_refresh"], ensure_ascii=False)[:120]), flush=True)

    # --- summaries ---
    summary = {}
    for phase in ("cold", "warm", "restore", "refresh-fast", "refresh-slow"):
        for candidate in sorted({r["candidate"] for r in records if r["phase"] == phase}):
            rows = [r for r in records if r["phase"] == phase and r["candidate"] == candidate]
            entry = {"paint_ms": B.stats([r["paint_ms"] for r in rows if r.get("paint_ms") is not None])}
            entry["errors"] = [r.get("error") for r in rows if r.get("error")]
            if phase in ("restore", "refresh-fast", "refresh-slow"):
                entry["restore_ms"] = B.stats([r["restore_ms"] for r in rows if r.get("restore_ms") is not None])
                entry["ready"] = [r["restore"]["ready"] for r in rows]
                entry["versions"] = sorted({r["restore"]["version"] for r in rows})
            if phase in ("refresh-fast", "refresh-slow"):
                entry["states"] = [r["state_after_refresh"] for r in rows]
            entry["load"] = [round(r["load_before"][0], 2) for r in rows]
            entry["at"] = rows[0]["at"]
            summary.setdefault(phase, {})[candidate] = entry
    B.write_json(ROOT / "summary.json", {"summary": summary, "candidates": {k: v["label"] for k, v in CANDIDATES.items()}})
    print("\n=== summary ===")
    for phase, groups in summary.items():
        for candidate, entry in groups.items():
            line = "%-13s %-13s n=%d" % (phase, candidate, entry["paint_ms"]["n"])
            if entry["paint_ms"].get("n"):
                if "restore_ms" in entry:
                    line += " paint_med=%.2f ready_med=%.2f" % (
                        entry["paint_ms"]["median"],
                        entry["restore_ms"].get("median", float("nan")))
                else:
                    line += " paint_med=%.2f [%.2f..%.2f]" % (
                        entry["paint_ms"]["median"], entry["paint_ms"]["min"], entry["paint_ms"]["max"])
            line += " load=%s" % entry["load"]
            if entry.get("errors"):
                line += " errors=%d" % len(entry["errors"])
            print(line)


if __name__ == "__main__":
    main()
