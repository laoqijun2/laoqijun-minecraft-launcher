#!/usr/bin/env python3
"""QML 界面测量（KDE Wayland 会话）：首帧 attach 代理、--measure-startup、空闲 RSS/PSS/CPU。

用法：
  scripts/measure-ui-rewrite.py attach  --bin <app> [--runs 5] [--cold]
  scripts/measure-ui-rewrite.py startup --bin <app> [--runs 7] [--cold]
  scripts/measure-ui-rewrite.py idle    --bin <app> --page home|download --render default|hardware|software [--runs 3]

口径：
- attach：正常启动（带 WAYLAND_DEBUG=1），取首个 wl_surface.attach 的 UTC 墙钟时间戳与启动前 UTC 墙钟之差（含 Qt 初始化、QML 外壳、首帧提交）。
- startup：启动器 --measure-startup 打印的 first frame（首个 frameSwapped；比 attach 略晚，不是同一口径）。
- idle：启动后等待 8 秒，测随后 10 秒的 CPU 并在末尾读取 RSS/PSS。默认不预置渲染偏好，可单独指定硬件或软件。
只依赖 Python 标准库；不修改真实 HOME/XDG 配置（临时目录 + 复制 kdeglobals）。
"""
import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REAL_HOME = os.environ.get('HOME', '')
WL_DISPLAY = os.environ.get('WAYLAND_DISPLAY', 'wayland-1')
RUNTIME_DIR = os.environ.get('XDG_RUNTIME_DIR', '/run/user/%d' % os.getuid())
ATTACH_RE = re.compile(r'\[(\d\d):(\d\d):(\d\d)\.(\d+)\] .*wl_surface#\d+\.attach')
FRAME_RE = re.compile(r'first frame: ([0-9.]+) ms')
CLK_TCK = os.sysconf('SC_CLK_TCK')


def make_home(copy_kde=True, render='default'):
    home = tempfile.mkdtemp(prefix='launcher-measure-')
    os.makedirs(os.path.join(home, '.config', 'kdedefaults'), exist_ok=True)
    os.makedirs(os.path.join(home, '.local', 'share', 'Local Launcher'), exist_ok=True)
    os.makedirs(os.path.join(home, '.cache'), exist_ok=True)
    if copy_kde:
        for src, dst in ((os.path.join(REAL_HOME, '.config', 'kdeglobals'), os.path.join(home, '.config', 'kdeglobals')),
                         (os.path.join(REAL_HOME, '.config', 'kdedefaults', 'kdeglobals'), os.path.join(home, '.config', 'kdedefaults', 'kdeglobals'))):
            if os.path.exists(src):
                shutil.copy(src, dst)
    setup = {'appearance': 'system', 'autoDetectJava': True, 'autoDownloadJava': True, 'completed': True,
             'downloadSourceMode': 0, 'proxyMode': 0, 'schema': 2}
    with open(os.path.join(home, '.local', 'share', 'Local Launcher', 'setup.json'), 'w') as f:
        json.dump(setup, f)
    if render != 'default':
        with open(os.path.join(home, '.local', 'share', 'Local Launcher', 'render.json'), 'w') as f:
            json.dump({'schema': 1, 'lowFootprint': render == 'software'}, f)
    return home


def base_env(home, extra=None):
    env = {'PATH': os.environ.get('PATH', '/usr/bin:/bin'), 'HOME': home,
           'XDG_CONFIG_HOME': os.path.join(home, '.config'),
           'XDG_CONFIG_DIRS': os.path.join(home, '.config', 'kdedefaults') + ':/etc/xdg',
           'XDG_DATA_HOME': os.path.join(home, '.local', 'share'),
           'XDG_CACHE_HOME': os.path.join(home, '.cache'),
           'WAYLAND_DISPLAY': WL_DISPLAY, 'XDG_RUNTIME_DIR': RUNTIME_DIR,
           'XDG_SESSION_TYPE': 'wayland', 'XDG_CURRENT_DESKTOP': 'KDE',
           'LANG': os.environ.get('LANG', 'zh_CN.UTF-8')}
    if extra:
        env.update(extra)
    return env


def terminate(proc):
    if proc.poll() is not None:
        return
    try:
        proc.terminate()
        proc.wait(timeout=2)
    except Exception:
        try:
            proc.kill()
            proc.wait(timeout=2)
        except Exception:
            pass


def median(values):
    ordered = sorted(values)
    n = len(ordered)
    if n == 0:
        return None
    return ordered[n // 2] if n % 2 else (ordered[n // 2 - 1] + ordered[n // 2]) / 2.0


def read_status(pid):
    out = {}
    try:
        with open('/proc/%d/status' % pid) as f:
            for line in f:
                if ':' in line:
                    key, value = line.split(':', 1)
                    out[key.strip()] = value.strip()
    except OSError:
        return None
    return out


def rss_kib(status):
    if not status:
        return None
    try:
        return int(status.get('VmRSS', '0').split()[0])
    except Exception:
        return None


def pss_kib(pid):
    try:
        with open('/proc/%d/smaps_rollup' % pid) as f:
            for line in f:
                if line.startswith('Pss:'):
                    return int(line.split()[1])
    except OSError:
        pass
    return None


def cpu_ticks(pid):
    try:
        with open('/proc/%d/stat' % pid) as f:
            parts = f.read().rsplit(')', 1)[1].split()
        return int(parts[11]) + int(parts[12])  # utime + stime (字段 14/15)
    except Exception:
        return None


def cmd_attach(args):
    binpath = os.path.abspath(args.bin)
    runs = []
    shared = None if args.cold else make_home()
    if shared:
        # 预热一次：QML/字体/图标缓存与 source probe 缓存就绪
        warm = subprocess.Popen([binpath], env=base_env(shared), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(4.0)
        terminate(warm)
    for i in range(args.runs):
        home = make_home() if args.cold else shared
        log = tempfile.NamedTemporaryFile(prefix='wl-attach-', suffix='.log', delete=False)
        log.close()
        t0 = time.time()
        try:
            with open(log.name, 'wb') as err:
                proc = subprocess.Popen([binpath], env=base_env(home, {'WAYLAND_DEBUG': '1'}),
                                        stdout=subprocess.DEVNULL, stderr=err)
                elapsed = None
                deadline = time.time() + 10.0
                while time.time() < deadline:
                    if proc.poll() is not None:
                        break
                    try:
                        with open(log.name, 'r', errors='replace') as f:
                            data = f.read()
                        match = ATTACH_RE.search(data)
                        if match:
                            hh, mm, ss, frac = int(match.group(1)), int(match.group(2)), int(match.group(3)), match.group(4)
                            attach = hh * 3600 + mm * 60 + ss + float('0.' + frac if len(frac) < 3 else frac[:3] + '.' + frac[3:] if False else ('0.' + frac[:6]))
                            elapsed = (attach - (t0 % 86400.0)) % 86400.0
                            break
                    except OSError:
                        pass
                    time.sleep(0.02)
                terminate(proc)
                runs.append(elapsed)
        finally:
            os.unlink(log.name)
        if args.cold:
            shutil.rmtree(home, ignore_errors=True)
        print('run %d: %s ms' % (i + 1, ('%.2f' % (runs[-1] * 1000.0)) if runs[-1] is not None else 'timeout'))
    if shared:
        shutil.rmtree(shared, ignore_errors=True)
    good = [r * 1000.0 for r in runs if r is not None]
    print('attach %s: n=%d median=%.2f ms min=%.2f max=%.2f' % ('cold' if args.cold else 'hot', len(good), median(good), min(good), max(good)))


def cmd_startup(args):
    binpath = os.path.abspath(args.bin)
    runs = []
    shared = None if args.cold else make_home()
    for i in range(args.runs):
        home = make_home() if args.cold else shared
        try:
            proc = subprocess.run([binpath, '--measure-startup'], env=base_env(home),
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=20, text=True)
            match = FRAME_RE.search(proc.stdout)
            value = float(match.group(1)) if match else None
        except subprocess.TimeoutExpired:
            value = None
        runs.append(value)
        if args.cold:
            shutil.rmtree(home, ignore_errors=True)
        print('run %d: %s ms' % (i + 1, ('%.2f' % value) if value is not None else 'timeout'))
    if shared:
        shutil.rmtree(shared, ignore_errors=True)
    good = [v for v in runs if v is not None]
    if good:
        print('measure-startup %s: n=%d median=%.2f ms min=%.2f max=%.2f' % ('cold' if args.cold else 'hot', len(good), median(good), min(good), max(good)))


def cmd_idle(args):
    binpath = os.path.abspath(args.bin)
    rows = []
    for i in range(args.runs):
        home = make_home(render=args.render)
        proc = None
        try:
            extra_env = dict(item.split('=', 1) for item in args.env)
            proc = subprocess.Popen([binpath, '--start-page', args.page], env=base_env(home, extra_env),
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            time.sleep(8.0)
            st1 = read_status(proc.pid)
            t1 = cpu_ticks(proc.pid)
            start = time.monotonic()
            ct1 = int(st1.get('voluntary_ctxt_switches', '0')) if st1 else 0
            time.sleep(10.0)
            st2 = read_status(proc.pid)
            t2 = cpu_ticks(proc.pid)
            elapsed = time.monotonic() - start
            ct2 = int(st2.get('voluntary_ctxt_switches', '0')) if st2 else 0
            if proc.poll() is not None or not rss_kib(st2) or t1 is None or t2 is None:
                raise SystemExit('run %d: process exited early or sample unavailable' % (i + 1))
            cpu_pct = (t2 - t1) / float(CLK_TCK) / elapsed * 100.0
            row = {'rss': rss_kib(st2), 'pss': pss_kib(proc.pid), 'anon': int(st2.get('RssAnon', '0').split()[0]),
                   'file': int(st2.get('RssFile', '0').split()[0]), 'shmem': int(st2.get('RssShmem', '0').split()[0]),
                   'threads': int(st2.get('Threads', '0')), 'cpu_pct': cpu_pct,
                   'ctxt': ct2 - ct1}
            rows.append(row)
            print('run %d: rss=%d KiB pss=%s KiB anon=%d file=%d shmem=%d threads=%d cpu=%.2f%% ctxt=%d' % (
                i + 1, row['rss'], row['pss'], row['anon'], row['file'], row['shmem'], row['threads'], row['cpu_pct'], row['ctxt']))
        finally:
            if proc is not None:
                terminate(proc)
            shutil.rmtree(home, ignore_errors=True)
    if rows:
        pss = [r['pss'] for r in rows if r['pss'] is not None]
        print('idle page=%s render=%s: n=%d rss_median=%d KiB pss_median=%s KiB cpu_median=%.2f%%' % (
            args.page, args.render, len(rows), median([r['rss'] for r in rows]),
            median(pss) if pss else 'n/a', median([r['cpu_pct'] for r in rows])))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='mode', required=True)
    p = sub.add_parser('attach'); p.add_argument('--bin', required=True); p.add_argument('--runs', type=int, default=5); p.add_argument('--cold', action='store_true')
    p = sub.add_parser('startup'); p.add_argument('--bin', required=True); p.add_argument('--runs', type=int, default=7); p.add_argument('--cold', action='store_true')
    p = sub.add_parser('idle'); p.add_argument('--bin', required=True); p.add_argument('--page', default='home'); p.add_argument('--render', choices=('default', 'hardware', 'software'), default='default'); p.add_argument('--runs', type=int, default=3); p.add_argument('--env', action='append', default=[], help='额外环境变量 KEY=VALUE，可重复')
    args = parser.parse_args()
    {'attach': cmd_attach, 'startup': cmd_startup, 'idle': cmd_idle}[args.mode](args)


if __name__ == '__main__':
    main()
