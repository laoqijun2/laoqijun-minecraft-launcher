#!/usr/bin/env python3
"""Focused final verification of the maintained local-launcher after merging integration.

Cold (empty HOME/XDG) and reopen (seeded instance, warm cache) first-paint times and the
restore-ready report, on the release build of the current tree. Raw results are written
under build/ticket-30-bench/startup-final/.
"""
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT / "startup-final"
ROUNDS = {"cold": 3, "warm": 3, "restore": 2}


def measure(home, data, cache, label, restore=False):
    env = B.make_env(home, data, cache, {})
    load = list(B.loadavg())
    app = B.App([B.PROD_APP, "--measure-restore" if restore else "--measure-startup"],
                env, ROOT / "logs" / (label + ".log"))
    try:
        app.wait(lambda a: a.paint_ms is not None, timeout=40, desc="first paint")
        record = {"paint_ms": app.paint_ms, "load_before": load, "load_after": list(B.loadavg())}
        if restore:
            app.wait(lambda a: a.restore is not None, timeout=60, desc="restore report")
            record["restore"] = dict(app.restore)
            record["restore_ms"] = app.restore["ms"]
        else:
            try:
                app.wait_exit(timeout=8)
            except Exception:
                record["exit_timeout"] = True
                app.kill()
            record["exit_code"] = app.proc.returncode
    finally:
        app.stop()
    return record


def main():
    ROOT.mkdir(parents=True, exist_ok=True)
    records = []
    raw = ROOT / "raw.jsonl"
    if raw.exists():
        raw.unlink()
    with B.Xvfb():
        for index in range(ROUNDS["cold"]):
            home, data, cache = B.fresh_dirs(ROOT / "data" / "cold", "run-%02d" % index, seed=False)
            record = {"phase": "cold", "round": index, **measure(home, data, cache, "cold-%02d" % index)}
            records.append(record)
            B.append_jsonl(raw, record)
            print("cold   %d paint=%.2f ms load=%.2f" % (index, record["paint_ms"], record["load_before"][0]), flush=True)
        # seeded data for warm + restore; one warm-up run to fill page/Qt caches
        warm_root = ROOT / "data" / "warm"
        home, data, cache = warm_root / "home", warm_root / "data", warm_root / "cache"
        for path in (home, data, cache):
            path.mkdir(parents=True, exist_ok=True)
        if not (data / "Local Launcher" / "instances.json").exists():
            B.seed_data(data, home)
        measure(home, data, cache, "warmup")
        for index in range(ROUNDS["warm"]):
            record = {"phase": "warm", "round": index, **measure(home, data, cache, "warm-%02d" % index)}
            records.append(record)
            B.append_jsonl(raw, record)
            print("warm   %d paint=%.2f ms load=%.2f" % (index, record["paint_ms"], record["load_before"][0]), flush=True)
        for index in range(ROUNDS["restore"]):
            record = {"phase": "restore", "round": index,
                      **measure(home, data, cache, "restore-%02d" % index, restore=True)}
            records.append(record)
            B.append_jsonl(raw, record)
            print("restore %d paint=%.2f ready=%.2f ms ready=%s version=%s load=%.2f" % (
                index, record["paint_ms"], record["restore_ms"], record["restore"]["ready"],
                record["restore"]["version"], record["load_before"][0]), flush=True)
    summary = {}
    for phase in ("cold", "warm", "restore"):
        rows = [r for r in records if r["phase"] == phase]
        entry = {"paint_ms": B.stats([r["paint_ms"] for r in rows]),
                 "load": [round(r["load_before"][0], 2) for r in rows]}
        if phase == "restore":
            entry["restore_ms"] = B.stats([r["restore_ms"] for r in rows])
            entry["ready"] = [r["restore"]["ready"] for r in rows]
            entry["versions"] = sorted({r["restore"]["version"] for r in rows})
        summary[phase] = entry
    B.write_json(ROOT / "summary.json", {"summary": summary, "records": records})


if __name__ == "__main__":
    main()
