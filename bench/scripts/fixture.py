#!/usr/bin/env python3
"""Ticket 30 benchmark fixture: a deterministic local game version + throttled HTTP server.

The fixture exercises the real install pipeline (version/index fetch over HTTP, client /
library / asset download, SHA1 validation, logging config) with a 1.20.1-shaped version
whose files are generated locally. It contains no Mojang or upstream binaries; everything
lives under the git-ignored build/ directory.

Usage:
  fixture.py make  --out DIR --port PORT [--assets N] [--asset-size BYTES]
  fixture.py serve --dir DIR --port PORT --log requests.jsonl [--rate-bytes N]
"""
import argparse
import hashlib
import json
import os
import random
import sys
import threading
import time
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def _bytes(seed, size):
    rng = random.Random(seed)
    return rng.randbytes(size)


def _sha1(data):
    return hashlib.sha1(data).hexdigest()


def _write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def build_fixture(out, port, asset_count=2000, asset_size=49152):
    files = os.path.join(out, "files")
    base = "http://127.0.0.1:%d" % port
    meta = {
        "port": port,
        "base": base,
        "version": "bench-1.0",
        "assetCount": asset_count,
        "assetSize": asset_size,
        "files": {},
        "bytes": {},
    }

    def emit(rel_url, data):
        path = rel_url.lstrip("/")
        _write(os.path.join(files, path), data)
        meta["files"][rel_url] = _sha1(data)
        meta["bytes"][rel_url] = len(data)
        return base + rel_url

    # Assets: unique content per object so all 2000 paths really download.
    objects = {}
    asset_bytes = 0
    rng = random.Random(20261222)
    for index in range(asset_count):
        data = _bytes(20260000 + index, asset_size)
        digest = _sha1(data)
        rel = "/assets/%s/%s" % (digest[:2], digest)
        emit(rel, data)
        objects["asset-%04d.ogg" % index] = {"hash": digest, "size": len(data)}
        asset_bytes += len(data)
    index_body = json.dumps({"objects": objects}, separators=(",", ":")).encode()
    index_url = emit("/bench-index.json", index_body)

    client = _bytes(111, 4 * 1024 * 1024)
    client_url = emit("/client.jar", client)

    libraries = []
    for index in range(8):
        data = _bytes(2000 + index, 128 * 1024)
        rel = "/maven/bench/lib%d/1.0/lib%d-1.0.jar" % (index, index)
        url = emit(rel, data)
        libraries.append({
            "name": "bench:lib%d:1.0" % index,
            "downloads": {"artifact": {
                "path": "bench/lib%d/1.0/lib%d-1.0.jar" % (index, index),
                "url": url, "sha1": _sha1(data), "size": len(data)}},
        })

    # Natives archive: a small ZIP stored as a library artifact (valid zip, deterministic).
    natives_path = os.path.join(out, "natives.zip")
    with zipfile.ZipFile(natives_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for index in range(24):
            info = zipfile.ZipInfo("bench/native-%02d.dat" % index, date_time=(2026, 12, 22, 0, 0, 0))
            archive.writestr(info, _bytes(3000 + index, 64 * 1024))
    with open(natives_path, "rb") as f:
        natives = f.read()
    natives_url = emit("/maven/bench/natives/1.0/natives-1.0-natives-linux.jar", natives)
    libraries.append({
        "name": "bench:natives:1.0:natives-linux",
        "downloads": {"artifact": {
            "path": "bench/natives/1.0/natives-1.0-natives-linux.jar",
            "url": natives_url, "sha1": _sha1(natives), "size": len(natives)}},
        "rules": [{"action": "allow", "os": {"name": "linux"}}],
    })

    logging = b'<Configuration status="WARN"><Appenders></Appenders></Configuration>\n'
    logging_url = emit("/logging.xml", logging)

    version = {
        "id": "bench-1.0",
        "type": "release",
        "mainClass": "net.minecraft.client.main.Main",
        "javaVersion": {"majorVersion": 17, "component": "java-runtime-gamma"},
        "arguments": {"game": [], "jvm": []},
        "downloads": {"client": {"url": client_url, "sha1": _sha1(client), "size": len(client)}},
        "libraries": libraries,
        "assetIndex": {"id": "bench-assets", "url": index_url,
                       "sha1": _sha1(index_body), "size": len(index_body)},
        "logging": {"client": {"argument": "-Dlog4j.configurationFile=${path}",
                               "file": {"id": "bench-logging.xml", "url": logging_url,
                                        "sha1": _sha1(logging), "size": len(logging)},
                               "type": "log4j2-xml"}},
    }
    version_body = json.dumps(version, separators=(",", ":")).encode()
    version_url = emit("/bench-1.0.json", version_body)

    # Long version list: target version first, then 599 snapshots (list scrolling workload).
    versions = [{"id": "bench-1.0", "type": "release", "url": version_url,
                 "releaseTime": "2026-12-22T00:00:00+00:00", "sha1": _sha1(version_body)}]
    for index in range(599):
        versions.append({"id": "24w%03da" % index, "type": "snapshot",
                         "url": base + "/missing/24w%03da.json" % index,
                         "releaseTime": "2026-12-22T00:00:00+00:00", "sha1": ""})
    manifest = {"latest": {"release": "bench-1.0", "snapshot": "24w598a"},
                "versions": versions}
    manifest_body = json.dumps(manifest, separators=(",", ":")).encode()
    emit("/version_manifest_v2.json", manifest_body)

    meta["versionBytes"] = len(version_body)
    meta["indexBytes"] = len(index_body)
    meta["libraryCount"] = len(libraries)
    meta["assetBytes"] = asset_bytes
    meta["downloadBytes"] = (len(client) + asset_bytes + sum(meta["bytes"][u] for u in meta["files"] if u.startswith("/maven/")))
    with open(os.path.join(out, "fixture.json"), "w") as f:
        json.dump(meta, f, indent=2, sort_keys=True)
    return meta


class _Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class _Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *args, **kwargs):
        pass

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path == "/version_manifest_v2.json" and getattr(self.server, "manifest_delay", 0) > 0:
            # Controlled slow background refresh: the launcher must stay usable while it waits.
            time.sleep(self.server.manifest_delay)
        started = time.monotonic()
        target = os.path.normpath(os.path.join(self.server.root, path.lstrip("/")))
        root = os.path.normpath(self.server.root)
        status = 200
        sent = 0
        if not target.startswith(root + os.sep) or not os.path.isfile(target):
            status = 404
            body = b"not found\n"
            self.send_response(404)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
                sent = len(body)
            except Exception:
                pass
        else:
            size = os.path.getsize(target)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(size))
            self.end_headers()
            try:
                with open(target, "rb") as f:
                    while True:
                        chunk = f.read(32768)
                        if not chunk:
                            break
                        self._throttle(len(chunk))
                        self.wfile.write(chunk)
                        sent += len(chunk)
            except Exception:
                pass
        if self.server.log_path:
            record = {"t_start": started, "t_end": time.monotonic(), "path": path,
                      "status": status, "bytes": sent}
            with self.server.log_lock:
                with open(self.server.log_path, "a") as log:
                    log.write(json.dumps(record) + "\n")
        self.close_connection = True

    def _throttle(self, size):
        rate = self.server.rate_bytes
        if not rate or rate <= 0:
            return
        with self.server.rate_lock:
            now = time.monotonic()
            start = max(now, self.server.next_slot)
            self.server.next_slot = start + size / float(rate)
            wait = start - now
        if wait > 0:
            time.sleep(wait)


def serve(directory, port, log_path=None, rate_bytes=None, manifest_delay=0.0):
    server = _Server(("127.0.0.1", port), _Handler)
    server.root = os.path.join(directory, "files")
    server.log_path = log_path
    server.rate_bytes = rate_bytes
    server.manifest_delay = manifest_delay
    server.rate_lock = threading.Lock()
    server.next_slot = 0.0
    server.log_lock = threading.Lock()
    server.serve_forever()


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    make = sub.add_parser("make")
    make.add_argument("--out", required=True)
    make.add_argument("--port", type=int, required=True)
    make.add_argument("--assets", type=int, default=2000)
    make.add_argument("--asset-size", type=int, default=49152)
    run = sub.add_parser("serve")
    run.add_argument("--dir", required=True)
    run.add_argument("--port", type=int, required=True)
    run.add_argument("--log")
    run.add_argument("--rate-bytes", type=float, default=0)
    run.add_argument("--manifest-delay-ms", type=float, default=0)
    args = parser.parse_args()
    if args.command == "make":
        meta = build_fixture(args.out, args.port, args.assets, args.asset_size)
        print(json.dumps({k: meta[k] for k in ("version", "assetCount", "assetSize",
                                              "libraryCount", "downloadBytes")}))
    elif args.command == "serve":
        serve(args.dir, args.port, args.log, args.rate_bytes, args.manifest_delay_ms / 1000.0)


if __name__ == "__main__":
    main()
