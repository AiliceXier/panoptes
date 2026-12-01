"""Evaluate measured B-task field evidence. Start with tools/field_record.example.json."""
import argparse
import json
import math
from pathlib import Path
import sys


WINDOW_MS = 60000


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


def field_report(record):
    record = object_value(record, "记录")
    checks = []
    source = record.get("recording")
    if source is not None and not isinstance(source, str):
        raise ValueError("recording 须为录像文件名或 null")
    distance = record.get("distance_m")
    if distance is not None and (type(distance) not in (int, float) or distance < 0
                                 or (type(distance) is float and not math.isfinite(distance))):
        raise ValueError("distance_m 须为非负有限距离或 null")
    clear = flag(record.get("unobstructed"), "unobstructed")
    live = flag(record.get("live_scene_confirmed"), "live_scene_confirmed")
    setup = None if None in (distance, clear, live) else distance >= 10 and clear and live
    detail = (f"实测 {distance} m，无遮挡={clear}，观察到实时画面={live}"
              if setup is not None else "需填写距离、无遮挡及实时画面确认")
    checks.append(("1.3 视距与实时画面", setup, detail))

    duration = integer(record.get("recording_ms"), "recording_ms")
    start = integer(record.get("window_start_ms"), "window_start_ms")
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
    checks.append(("1.4 人工观察连续显示率 ≥90%", continuity, detail))

    resolution = record.get("resolution_px")
    if resolution is None:
        resolution = [None, None]
    if not isinstance(resolution, list) or len(resolution) != 2:
        raise ValueError("resolution_px 须为 [宽, 高] 或 null")
    width, height = (integer(v, "分辨率") for v in resolution)
    meets_resolution = None if None in (width, height) else width >= 320 and height >= 240
    checks.append(("1.7 接收画面分辨率 ≥320×240", meets_resolution,
                   "待测" if meets_resolution is None else f"{width}×{height} 像素"))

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
    checks.append(("1.7 同窗实际显示帧率 ≥10 fps", fps_pass, detail))

    basic, advanced, readings = optical(record.get("optical_samples"))
    checks.append(("1.6 光学延迟样本 ≤500 ms", basic, readings))
    passed = all(result is True for _, result, _ in checks)
    summary = "FAIL" if any(result is False for _, result, _ in checks) else status(True if passed else None)
    lines = ["B 题现场记录（1.3、1.4、1.6、1.7）"]
    lines.append(f"录像标识：{source or '未填写'}（本报告根据人工录入的数据计算）")
    lines += [f"[{status(result)}] {name}　{detail}" for name, result, detail in checks]
    lines += [f"[{summary}] 本记录所列基本项",
              f"[{status(advanced)}] 1.6 进阶延迟样本 ≤250 ms",
              "人工录像标注用于连续显示率，LCD 新增帧数用于平均帧率，慢动作同屏秒表用于光学延迟。"]
    return "\n".join(lines) + "\n", 0 if passed else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("record", type=Path, help="Filled field record JSON")
    parser.add_argument("--out", type=Path, help="Also write the UTF-8 report to this path")
    args = parser.parse_args()
    try:
        if args.out and args.out.resolve() == args.record.resolve():
            raise ValueError("报告输出路径与输入记录相同")
        with args.record.open(encoding="utf-8-sig") as input_file:
            report, result = field_report(json.load(input_file))
        if args.out:
            args.out.write_text(report, encoding="utf-8")
    except (OSError, ValueError) as exc:
        parser.exit(2, f"无法生成现场报告：{exc}\n")
    sys.stdout.buffer.write(report.encode("utf-8"))
    return result


if __name__ == "__main__":
    raise SystemExit(main())
