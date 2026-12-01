"""Evaluate B-task field evidence from a basic or physical recovery field record."""
import argparse
import json
import math
import ntpath
from pathlib import Path
import sys
import unicodedata


WINDOW_MS = 60000
ANSWER = {True: "是", False: "否", None: "待记录"}


def integer(value, name):
    if value is not None and (type(value) is not int or value < 0):
        raise ValueError(f"{name} 须为非负整数或 null")
    return value


def flag(value, name):
    if value is not None and not isinstance(value, bool):
        raise ValueError(f"{name} 须为 true、false 或 null")
    return value


def object_value(value, name):
    if not isinstance(value, dict):
        raise ValueError(f"{name} 须为对象")
    return value


def recording_source(record):
    source = record.get("recording")
    if source is not None and not isinstance(source, str):
        raise ValueError("recording 须为录像文件名或唯一标识或 null")
    source = source.strip() if source else ""
    return source if ntpath.basename(source) not in ("", ".", "..") else None


def recording_key(source):
    # The field computer may differ from the one that recorded the clip.
    key = ntpath.normpath(unicodedata.normalize("NFC", source))
    # Drive-qualified and UNC paths identify Windows volumes. Keep the spelling
    # of case in other identifiers, which can refer to case-sensitive files.
    return ntpath.normcase(key) if ntpath.splitdrive(key)[0] else key


def status(meets):
    if meets is None:
        return "INCOMPLETE"
    return "PASS" if meets else "FAIL"


def invalid_duration(intervals, start, duration):
    """Union on the recording timeline, clipped to the selected half-open window."""
    if intervals is None:
        return None
    if not isinstance(intervals, list):
        raise ValueError("invalid_intervals 须为区间数组或 null")
    clipped = []
    for i, item in enumerate(intervals, 1):
        point = object_value(item, f"无效段 {i}")
        left = integer(point.get("start_ms"), f"无效段 {i} 开始")
        right = integer(point.get("end_ms"), f"无效段 {i} 结束")
        if left is None or right is None:
            return None
        if right <= left or (duration is not None and right > duration):
            raise ValueError(f"无效段 {i} 起止颠倒、为空或超出录像")
        if start is not None:
            a, b = max(left, start), min(right, start + WINDOW_MS)
            if b > a:
                clipped.append((a, b))
    if start is None:
        return None
    cursor, total = start, 0
    for left, right in sorted(clipped):
        total += max(0, right - max(left, cursor))
        cursor = max(cursor, right)
    return total


def optical(samples):
    if samples is not None and not isinstance(samples, list):
        raise ValueError("optical_samples 须为成对读数数组或 null")
    delays = []
    for i, item in enumerate(samples or [], 1):
        pair = object_value(item, f"光学样本 {i}")
        reference = integer(pair.get("reference_ms"), f"光学样本 {i} 的现场读数")
        screen = integer(pair.get("screen_ms"), f"光学样本 {i} 的接收屏读数")
        if reference is None or screen is None:
            continue
        if reference < screen:
            raise ValueError(f"光学样本 {i} 的现场读数小于接收屏读数，请核对同帧和秒表跨分、回绕")
        delays.append(reference - screen)
    detail = "未录入同帧慢动作秒表读数"
    if samples:
        detail = f"完整样本 {len(delays)}/{len(samples)}"
    if delays:
        detail += f"，延迟 {', '.join(str(v) for v in delays)} ms，样本最大值 {max(delays)} ms"
    complete = bool(delays) and len(delays) == len(samples)
    def within(limit):
        if delays and max(delays) > limit:
            return False
        return True if complete else None
    return within(500), within(250), detail


def distance_value(record):
    distance = record.get("distance_m")
    if distance is not None and (type(distance) not in (int, float) or distance < 0
                                 or (type(distance) is float and not math.isfinite(distance))):
        raise ValueError("distance_m 须为非负有限距离或 null")
    return distance


def display_window_checks(record, start, duration):
    covered = duration is not None and start is not None and start + WINDOW_MS <= duration
    window_note = (f"录像选窗 [{start}, {start + WINDOW_MS}) ms"
                   if covered else "录像及起点须覆盖选定的连续 60000 ms")
    reviewed = flag(record.get("visual_review_complete"), "visual_review_complete")
    bad = invalid_duration(record.get("invalid_intervals"), start, duration)
    continuity = None
    detail = window_note
    if covered and reviewed and bad is not None:
        good = WINDOW_MS - bad
        continuity = good >= 54000
        detail += f"，无效并集 {bad} ms，有效 {good} ms，连续显示率 {100 * good / WINDOW_MS:.3f}%"
    elif covered:
        detail += "，需确认完整审片并填写无效段（无异常填 []）"
    visual = continuity, detail

    count = record.get("lcd_count")
    count = {} if count is None else object_value(count, "lcd_count")
    a, b, first, last = (integer(count.get(key), f"lcd_count.{key}")
                         for key in ("start_ms", "end_ms", "start_n", "end_n"))
    uninterrupted = flag(count.get("uninterrupted"), "lcd_count.uninterrupted")
    if a is not None and b is not None and b <= a:
        raise ValueError("lcd_count.end_ms 须大于 start_ms")
    if any(value is not None and value > 0xffffffff for value in (first, last)):
        raise ValueError("屏幕角标 N 超出 32 位无符号计数范围")
    fps_pass, detail = None, "缺少接收屏两个 N 读数或计数时刻"
    if None not in (a, b, first, last):
        detail = f"从 {a} 到 {b} ms，N {first} → {last}"
        if last < first or uninterrupted is not True:
            detail += "，计数回退、跨重启/回绕或连续性未确认，请复核或重测"
        else:
            frames = last - first
            detail += f"，新增 {frames} 帧，计数区间平均 {1000 * frames / (b - a):.3f} fps"
            if covered and a == start and b == start + WINDOW_MS:
                fps_pass = frames >= 600
            else:
                detail += "，无法用于所选 60 秒窗口"
    return visual, (fps_pass, detail)


def field_report(record):
    record = object_value(record, "记录")
    checks = []
    source = recording_source(record)
    identified = True if source else None
    distance = distance_value(record)
    clear = flag(record.get("unobstructed"), "unobstructed")
    live = flag(record.get("live_scene_confirmed"), "live_scene_confirmed")
    setup = all_checked([None if distance is None else distance >= 10, clear, live])
    detail = (f"距离 {distance if distance is not None else '待测'} m，无遮挡={ANSWER[clear]}，"
              f"观察到实时画面={ANSWER[live]}")
    checks.append(("1.3 视距与实时画面", setup, detail))

    duration = integer(record.get("recording_ms"), "recording_ms")
    start = integer(record.get("window_start_ms"), "window_start_ms")
    visual, fps = display_window_checks(record, start, duration)
    checks.append(("1.4 人工观察连续显示率 ≥90%", *visual))

    resolution = record.get("resolution_px")
    if resolution is None:
        resolution = [None, None]
    if not isinstance(resolution, list) or len(resolution) != 2:
        raise ValueError("resolution_px 须为 [宽, 高] 或 null")
    width, height = (integer(v, "分辨率") for v in resolution)
    meets_resolution = None if None in (width, height) else width >= 320 and height >= 240
    checks.append(("1.7 接收画面分辨率 ≥320×240", meets_resolution,
                   "待测" if meets_resolution is None else f"{width}×{height} 像素"))

    checks.append(("1.7 同窗实际显示帧率 ≥10 fps", *fps))

    basic, advanced, readings = optical(record.get("optical_samples"))
    checks.append(("1.6 光学延迟样本 ≤500 ms", basic, readings))
    overall = all_checked([identified] + [result for _, result, _ in checks])
    lines = ["B 题现场记录（1.3、1.4、1.6、1.7）"]
    lines.append(f"[{status(identified)}] 录像标识：{source or '未填写'}（本报告根据人工录入的数据计算）")
    lines += [f"[{status(result)}] {name}　{detail}" for name, result, detail in checks]
    lines += [f"[{status(overall)}] 本记录所列基本项",
              f"[{status(all_checked([identified, advanced]))}] 1.6 进阶延迟样本 ≤250 ms",
              "人工录像标注用于连续显示率，LCD 新增帧数用于平均帧率，慢动作同屏秒表用于光学延迟。"]
    return "\n".join(lines) + "\n", 0 if overall is True else 1


def all_checked(results):
    if False in results:
        return False
    return None if None in results else True


def recovery_round(trial, number, common, prior_spans):
    trial = object_value(trial, f"第 {number} 轮")
    source = recording_source(trial)
    duration = integer(trial.get("recording_ms"), "recording_ms")
    distance = distance_value(trial)
    clear = flag(trial.get("unobstructed"), "unobstructed")
    live = flag(trial.get("live_scene_confirmed"), "live_scene_confirmed")
    enclosed = flag(trial.get("powered_camera_and_antenna_enclosed"), "powered_camera_and_antenna_enclosed")
    automatic = flag(trial.get("automatic_recovery"), "automatic_recovery")
    lost, opened, first, still_lost = (integer(trial.get(name), name) for name in (
        "loss_confirmed_ms", "box_open_ms", "first_fresh_frame_ms", "no_fresh_through_ms"))
    if first is not None and still_lost is not None:
        raise ValueError("已复显和持续未复显两种记录只能填写一种")
    last_observed = first if first is not None else still_lost
    events = [t for t in (lost, opened, last_observed) if t is not None]
    if events != sorted(events) or (duration is not None and any(t > duration for t in events)):
        raise ValueError("事件次序应为确认断链、开盖、复显或观察结束，且均落在录像内")

    setup = all_checked([None if distance is None else distance == 10, clear, live, enclosed])
    hold = None if lost is None or opened is None else opened - lost
    restored = None
    delay_note = "缺少开盖或首次新画面的时刻"
    if opened is not None and first is not None:
        delay = first - opened
        restored = delay <= 5000
        delay_note = f"开盖 {opened} ms，首次新画面 {first} ms，用时 {delay} ms"
    elif opened is not None and still_lost is not None:
        elapsed = still_lost - opened
        restored = False if elapsed >= 5000 else None
        delay_note = f"开盖后连续观察 {elapsed} ms，仍未见新画面"

    visual, fps = display_window_checks(trial, first, duration)
    distinct = None
    evidence = source or "缺录像标识"
    if source and lost is not None and first is not None and duration is not None:
        end = first + WINDOW_MS
        if end <= duration:
            spans = prior_spans.setdefault(recording_key(source), [])
            overlap = any(lost < previous_end and end > previous_start for previous_start, previous_end in spans)
            spans.append((lost, end))
            distinct = None if overlap else True
            evidence += "，与其他轮次重叠" if overlap else f"，本轮区间 [{lost}, {end}) ms"
    checks = [
        ("10 m 视距、正常实时传输、带电摄像头及天线整体入盒", setup,
         f"距离 {distance if distance is not None else '待测'} m，无遮挡={ANSWER[clear]}，"
         f"实时={ANSWER[live]}，带电整机入盒={ANSWER[enclosed]}"),
        ("真断链持续 ≥10000 ms", None if hold is None else hold >= 10000,
         "缺持续断链起点或开盖时刻" if hold is None else f"确认断链 {lost} ms，开盖 {opened} ms，保持 {hold} ms"),
        ("开盖后 ≤5000 ms 复显", restored, delay_note),
        ("无人工重启或重新配对", automatic, ""),
        ("首幅新画面起 60 s 连续显示率 ≥90%", *visual),
        ("同窗实际显示帧率 ≥10 fps", *fps),
        ("本轮独立录像证据", distinct, evidence),
    ]
    result = all_checked([common] + [met for _, met, _ in checks])
    lines = [f"[{status(result)}] 第 {number} 轮"]
    lines += [f"  [{status(met)}] {name}　{detail}".rstrip() for name, met, detail in checks]
    return result, lines


def recovery_report(record):
    record = object_value(record, "遮挡恢复记录")
    box = flag(record.get("official_verified_box"), "official_verified_box")
    camera = flag(record.get("camera_battery"), "camera_battery")
    screen = flag(record.get("screen_battery"), "screen_battery")
    # Power source is recorded as context. Clause 2.5 requires continued camera power.
    lines = ["B 题现场记录（2.5 实体屏蔽盒，人工录像标注）",
             f"[{status(box)}] 三轮均使用主办方统一提供、经验证能切断本系统链路的带盖金属屏蔽盒",
             f"三轮供电方式记录　摄像头用电池={ANSWER[camera]}，"
             f"接收屏用电池={ANSWER[screen]}"]
    rounds = record.get("rounds")
    rounds = [] if rounds is None else rounds
    if not isinstance(rounds, list) or len(rounds) > 3:
        raise ValueError("rounds 须为本组三轮的记录数组")
    spans, results = {}, []
    for i in range(3):
        trial = rounds[i] if i < len(rounds) and rounds[i] is not None else {}
        try:
            met, details = recovery_round(trial, i + 1, box, spans)
        except ValueError as exc:
            raise ValueError(f"第 {i + 1} 轮：{exc}") from exc
        results.append(met)
        lines.extend(details)
    total = all_checked(results)
    lines.append(f"[{status(total)}] 2.5 三轮实体遮挡恢复")
    return "\n".join(lines) + "\n", 0 if total is True else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path, help="Filled field record JSON")
    parser.add_argument("--recovery", action="store_true", help="Evaluate three physical shield-box trials (2.5)")
    parser.add_argument("--out", type=Path, help="Also write the UTF-8 report to this path")
    args = parser.parse_args()
    try:
        if args.out and args.out.resolve() == args.record.resolve():
            raise ValueError("报告输出路径与输入记录相同")
        with args.record.open(encoding="utf-8-sig") as input_file:
            evaluate = recovery_report if args.recovery else field_report
            report, result = evaluate(json.load(input_file))
        if args.out:
            args.out.write_text(report, encoding="utf-8")
    except (OSError, ValueError) as exc:
        parser.exit(2, f"无法生成现场报告：{exc}\n")
    sys.stdout.buffer.write(report.encode("utf-8"))
    return result


if __name__ == "__main__":
    raise SystemExit(main())
