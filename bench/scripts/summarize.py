#!/usr/bin/env python3
"""Render ticket-30 raw benchmark results into markdown tables for the evidence doc."""
import json
import statistics
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import benchlib as B

ROOT = B.OUT


def load_jsonl(path):
    path = Path(path)
    if not path.exists():
        return []
    return [json.loads(line) for line in path.read_text().splitlines() if line.strip()]


def fmt(value, digits=1):
    if value is None:
        return "—"
    return ("%." + str(digits) + "f") % value


def stat_row(name, values, extra=None):
    values = [v for v in values if v is not None]
    cells = [name, str(len(values))]
    if values:
        cells += [fmt(statistics.median(values)), fmt(statistics.mean(values)),
                  fmt(min(values)), fmt(max(values))]
    else:
        cells += ["—", "—", "—", "—"]
    if extra is not None:
        cells.append(extra)
    return "| " + " | ".join(cells) + " |"


def startup_tables():
    records = load_jsonl(ROOT / "startup" / "raw.jsonl")
    out = []
    labels = {"widgets": "Qt Widgets（生产 local-launcher）",
              "quick-gl": "Qt Quick 默认 RHI/OpenGL",
              "quick-sw": "Qt Quick software 后端",
              "widgets-bench": "Qt Widgets 基准驱动（Home/CatalogDialog）"}
    phases = [("cold", "冷启动：空 HOME/XDG，首次打开到首页首帧"),
              ("warm", "再次打开：已有实例/账号与热缓存，到首页首帧"),
              ("restore", "恢复到可启动：首帧 + 必要本地检查完成"),
              ("refresh-fast", "后台刷新（清单立即返回）恢复到可启动"),
              ("refresh-slow", "后台刷新（清单延迟 4 s）恢复到可启动")]
    for phase, title in phases:
        rows = [r for r in records if r["phase"] == phase]
        if not rows:
            continue
        out.append("### " + title)
        out.append("")
        if phase in ("refresh-fast", "refresh-slow"):
            cands = sorted({r["candidate"] for r in rows})
            out.append("| 候选 | n | 首帧中位 ms | 就绪中位 ms | 就绪/版本 | 刷新后状态 | 负载 |")
            out.append("| --- | --- | --- | --- | --- | --- | --- |")
            for cand in cands:
                sub = [r for r in rows if r["candidate"] == cand]
                ready = [r["restore_ms"] for r in sub if r.get("restore_ms") is not None]
                paint = [r["paint_ms"] for r in sub if r.get("paint_ms") is not None]
                states = []
                for r in sub:
                    s = r.get("state_after_refresh") or {}
                    states.append("%s/%s" % (s.get("badge", "?"), s.get("title", "?"))
                                  if s else "未记录")
                out.append("| %s | %d | %s | %s | %s | %s | %s |" % (
                    labels.get(cand, cand), len(sub), fmt(statistics.median(paint)) if paint else "—",
                    fmt(statistics.median(ready)) if ready else "—",
                    ",".join(sorted({str(r.get("restore", {}).get("ready")) for r in sub})),
                    "; ".join(states), ",".join("%.1f" % r["load_before"][0] for r in sub)))
            out.append("")
            continue
        out.append("| 候选 | n | 中位 ms | 均值 ms | 最小 ms | 最大 ms | 负载均值 |")
        out.append("| --- | --- | --- | --- | --- | --- | --- |")
        for cand in ("widgets", "quick-sw", "quick-gl"):
            sub = [r for r in rows if r["candidate"] == cand]
            if not sub:
                continue
            values = [r["paint_ms"] for r in sub if r.get("paint_ms") is not None]
            load = statistics.mean([r["load_before"][0] for r in sub])
            out.append(stat_row(labels.get(cand, cand), values, fmt(load)))
        if phase == "restore":
            out.append("")
            out.append("| 候选 | n | 就绪中位 ms | 就绪均值 ms | 最小 ms | 最大 ms | ready |")
            out.append("| --- | --- | --- | --- | --- | --- | --- |")
            for cand in ("widgets", "quick-sw", "quick-gl"):
                sub = [r for r in rows if r["candidate"] == cand]
                values = [r["restore_ms"] for r in sub if r.get("restore_ms") is not None]
                out.append(stat_row(labels.get(cand, cand), values,
                                    ",".join(sorted({str(r["restore"]["ready"]) for r in sub})) if sub else "—"))
        out.append("")
    # paired differences for cold/warm/restore
    for phase in ("cold", "warm", "restore"):
        rows = [r for r in records if r["phase"] == phase and r.get("paint_ms") is not None]
        rounds = sorted({r["round"] for r in rows})
        out.append("### 同轮配对差（%s，Widgets − 其它）" % phase)
        out.append("")
        out.append("| 轮次 | 候选 | 对比 Widgets 首帧差 ms |")
        out.append("| --- | --- | --- |")
        for rnd in rounds:
            widgets = next((r for r in rows if r["round"] == rnd and r["candidate"] == "widgets"), None)
            for cand in ("quick-sw", "quick-gl"):
                other = next((r for r in rows if r["round"] == rnd and r["candidate"] == cand), None)
                if widgets and other:
                    out.append("| %d | %s | %s |" % (rnd, labels[cand], fmt(widgets["paint_ms"] - other["paint_ms"])))
        out.append("")
    return "\n".join(out)


def interaction_tables():
    path = ROOT / "interaction" / "summary.json"
    if not path.exists():
        return ""
    data = json.loads(path.read_text())
    s = data["summary"]
    labels = {"widgets": "Qt Widgets 基准驱动", "quick-sw": "Qt Quick software 后端",
              "quick-gl": "Qt Quick 默认 RHI/OpenGL"}
    out = ["### 安装工作负载", "",
           "夹具：%d 个资源对象 × %d B + 客户端/库/原生库/日志，共 %.1f MB；本地 HTTP 服务器限速 %.1f MB/s；600 个版本的长列表。" % (
               data["fixture"]["assetCount"], data["fixture"]["assetSize"],
               data["fixture"]["downloadBytes"] / 1048576.0, data["rate_mb"]), "",
           "| 候选 | 尝试 | 安装耗时 ms（中位/范围） | 启动器 RSS 峰值 kB | RSS 均值 kB | 启动器 CPU 秒（中位/范围） | 下载跨度 ms（中位/范围） | 负载 |",
           "| --- | --- | --- | --- | --- | --- | --- | --- |"]
    for cand in ("widgets", "quick-sw", "quick-gl"):
        if cand not in s:
            continue
        e = s[cand]
        inst = e["install_ms"]
        out.append("| %s | %d | %s（%s–%s） | %s | %s | %s（%s–%s） | %s（%s–%s） | %s |" % (
            labels[cand], e["trials"], fmt(inst["median"]), fmt(inst["min"]), fmt(inst["max"]),
            e["launcher_rss_max_kb"], e["launcher_rss_avg_kb"],
            fmt(e["launcher_cpu_s"]["median"]), fmt(e["launcher_cpu_s"]["min"]), fmt(e["launcher_cpu_s"]["max"]),
            fmt(e["server_download_span_ms"]["median"]), fmt(e["server_download_span_ms"]["min"]),
            fmt(e["server_download_span_ms"]["max"]), ",".join("%.1f" % v for v in e["load_start"])))
    out += ["", "### 下载/校验期间的实时输入反馈（XTest 真实输入 → 可见像素变化）", "",
            "| 候选 | 动作 | n | 中位 ms | 均值 ms | 最小 ms | 最大 ms | 超时 |",
            "| --- | --- | --- | --- | --- | --- | --- | --- |"]
    names = {"scroll": "滚轮滚版本列表", "row-click": "点击另一版本行（预览区变化）",
             "check-click": "点击「重新检查」按钮"}
    for cand in ("widgets", "quick-sw", "quick-gl"):
        if cand not in s:
            continue
        for action in ("scroll", "row-click", "check-click"):
            st = s[cand]["by_action_ms"].get(action)
            if st and st.get("n"):
                out.append("| %s | %s | %d | %s | %s | %s | %s | %d |" % (
                    labels[cand], names[action], st["n"], fmt(st["median"]), fmt(st["mean"]),
                    fmt(st["min"]), fmt(st["max"]), st.get("timeouts", 0)))
    out += ["", "实例切换（打开下拉并选中下一实例）：", "",
            "| 候选 | n | 全部切换成功 | 弹层出现/发现 ms 中位 | 选中→列表文字变化 ms 中位 |",
            "| --- | --- | --- | --- | --- |"]
    for cand in ("widgets", "quick-sw", "quick-gl"):
        if cand not in s:
            continue
        sw = s[cand]["instance_switch"]
        out.append("| %s | %d | %s | %s | %s |" % (
            labels[cand], sw["n"], "是" if sw["all_changed"] else "否",
            fmt(sw.get("open_ms_med")),
            fmt(sw["commit_to_feedback_ms"].get("median")) if sw["commit_to_feedback_ms"].get("n") else "—"))
    out.append("")
    out.append("说明：Widgets 的下拉是独立 X 窗口，Quick 的弹层在窗口内，harness 对弹层的发现方式不同；"
               "`open_ms_med` 对 Quick 含 harness 的 0.5 s 探测等待，不可直接比较，只作条件记录；"
               "选中后到实例文字变化的延迟才是同口径反馈。")
    out.append("")
    return "\n".join(out)


def extract_tables():
    path = ROOT / "extract" / "summary.json"
    if not path.exists():
        return ""
    data = json.loads(path.read_text())
    out = ["### 解压（原生库）期间", "",
           "合成大原生库压缩包 %d 字节（200 × 128 KiB 条目）加在真实 1.20.1 布局上；"
           "原版 1.20.1 的 7 个 LWJGL 原生库作为对照。" % data.get("big_natives_bytes", 0), "",
           "| 候选 | 工作负载 | n | 点击启动→首个可见界面变化 ms | 注入点击→目录窗出现 ms | 负载 |",
           "| --- | --- | --- | --- | --- | --- |"]
    labels = {"widgets": "Qt Widgets 生产界面", "quick-sw": "Qt Quick software 后端"}
    for cand, profiles in data["summary"].items():
        for profile in ("normal", "big-natives"):
            if profile not in profiles:
                continue
            p = profiles[profile]
            out.append("| %s | %s | %d | %s | %s | %s |" % (
                labels.get(cand, cand), "原版 1.20.1" if profile == "normal" else "追加 25 MiB 原生库压缩包",
                p["launch_click_to_ui_ms"]["n"], fmt(p["launch_click_to_ui_ms"].get("median")),
                fmt(p["inject_to_catalog_ms"].get("median")),
                ",".join("%.1f" % v for v in p["load"])))
    out.append("")
    return "\n".join(out)


def game_tables():
    records = load_jsonl(ROOT / "game" / "raw.jsonl")
    if not records:
        return ""
    labels = {"widgets": "Qt Widgets（生产 local-launcher）", "quick-sw": "Qt Quick software 后端"}
    out = ["### 真实 Minecraft 1.20.1：点击启动到可交互、三种窗口行为", "",
           "| 候选 | 模式 | 首帧 ms | 就绪 ms | 点击→UI变化 ms | 点击→游戏窗 ms | 点击→主菜单 ms | 备注 |",
           "| --- | --- | --- | --- | --- | --- | --- | --- |"]
    mode_names = {"keep": "窗口保持（keep）", "hide": "隐藏后恢复（hide-until-exit）",
                  "quit": "完全退出（quit-on-success）"}
    for cand in ("widgets", "quick-sw"):
        for mode in ("keep", "hide", "quit"):
            r = next((x for x in records if x["candidate"] == cand and x["mode"] == mode), None)
            if not r:
                continue
            extra = []
            if r.get("error"):
                extra.append("error=" + str(r["error"]))
            if mode == "hide":
                extra.append("隐藏@%s ms" % fmt(r.get("launcher_hidden_ms")))
                extra.append("恢复@%s ms" % fmt(r.get("launcher_restored_ms")))
                extra.append("恢复=%s" % r.get("launcher_restored_after_game_end"))
            if mode == "keep":
                extra.append("运行中可见=%s" % r.get("launcher_viewable_after_sample"))
            if mode == "quit":
                extra.append("启动器退出@%s ms code=%s 残留进程=%s 残留窗口=%s 游戏存活=%s 游戏窗=%s" % (
                    fmt(r.get("launcher_exit_ms")), r.get("launcher_exit_code"),
                    r.get("launcher_residual_process"), r.get("launcher_residual_window"),
                    r.get("game_alive_after_launcher_exit"),
                    r.get("game_window_after_launcher_exit")))
            out.append("| %s | %s | %s | %s | %s | %s | %s | %s |" % (
                labels.get(cand, cand), mode_names[mode], fmt(r.get("paint_ms")), fmt(r.get("ready_ms")),
                fmt(r.get("click_to_ui_ms")), fmt(r.get("click_to_game_window_ms")),
                fmt(r.get("click_to_title_ms")), "；".join(extra)))
    out.append("")
    out.append("主菜单检测：隐藏/退出模式下启动器窗口不可见或已退出，对不被遮挡的游戏窗口截图，按亮度 35–115、彩色像素 >20%、"
               "红色主导像素 <25% 且连续两帧判定主菜单（区分红色 Mojang 启动画面与首次引导页）；实例预置 options.txt 跳过首次引导。"
               "保持模式在无合成器的 Xvfb 上启动器窗口遮住 854×480 游戏窗口，无法从 X 像素采样主菜单，只记录点击→游戏窗映射、"
               "启动器保持可见与资源；主菜单可交互截图由隐藏/退出模式覆盖。")
    out.append("")
    out += ["", "### 空闲与游戏运行期间资源（各自进程，采样 12 s）", "",
            "| 候选 | 模式 | 进程 | RSS 均值 kB | RSS 峰值 kB | CPU 秒 | 占单核 % | 负载 |",
            "| --- | --- | --- | --- | --- | --- | --- | --- |"]
    for cand in ("widgets", "quick-sw"):
        for mode in ("idle", "keep", "hide"):
            r = next((x for x in records if x["candidate"] == cand and x["mode"] == mode), None)
            if not r:
                continue
            launcher_pid = r.get("launcher_pid")
            for pid, entry in (r.get("resources") or {}).items():
                try:
                    is_launcher = int(pid) == int(launcher_pid)
                except (TypeError, ValueError):
                    is_launcher = False
                role = "启动器" if is_launcher else "游戏（Java）"
                load = r.get("load_during") or r.get("load_start")
                out.append("| %s | %s | %s | %s | %s | %s | %s | %s |" % (
                    labels.get(cand, cand), {"idle": "首页空闲", "keep": "游戏运行·窗口保持",
                                             "hide": "游戏运行·启动器隐藏"}[mode],
                    role, fmt(entry["rss_avg_kb"], 0), entry["rss_max_kb"],
                    fmt(entry["cpu_total_s"], 2),
                    fmt(entry["cpu_total_s"] / 12.0 * 100.0, 1),
                    ",".join("%.1f" % v for v in (load or []))))
    out.append("")
    out.append("说明：空闲/运行时窗口可见性、隐藏与恢复、退出后残留进程等字段见上表备注与 raw.jsonl；"
               "资源只统计各自进程的 /proc 采样，不含 Xvfb 与 llvmpipe 的系统开销。")
    out.append("")
    return "\n".join(out)


def main():
    sections = [startup_tables(), interaction_tables(), extract_tables(), game_tables()]
    text = "\n".join(section for section in sections if section)
    target = ROOT / "tables.md"
    target.write_text(text)
    print(text)
    print("\nwritten:", target)


if __name__ == "__main__":
    main()
