"""Read the acquisition program's exports, one frame at a time."""
import csv
from dataclasses import dataclass
from itertools import groupby, zip_longest
from pathlib import Path

import numpy as np

POINTS = 3648
HEADER = 'frame,captured_local,exposure_ms,model,serial,source,full_scale,sdk_saturation,pixel,wavelength_nm,intensity'.split(',')


@dataclass
class Measurement:
    axis: np.ndarray
    calibrated: bool
    intensity: np.ndarray
    device: tuple
    exposure: float
    frames: int
    rejected: int


def _excel(path):
    from openpyxl import load_workbook
    book = load_workbook(path, read_only=True, data_only=True, keep_links=False)
    try:
        if not {'光谱', '帧信息'} <= set(book.sheetnames):
            raise ValueError('需要本程序导出的“光谱”和“帧信息”两张表')
        data = book['光谱'].values
        info = book['帧信息'].values
        next(data, None)
        pixels, waves, labels = next(data, ()), next(data, ()), next(info, ())
        if (not pixels or pixels[0] != '像素编号' or len(pixels) != POINTS + 1 or
                not waves or waves[0] != '波长 (nm)' or labels[:2] != ('帧号', '采集时间')):
            raise ValueError('光谱表头或帧信息格式不符，请使用原始导出文件')
        positions = (pixels[1:], waves[1:] if len(waves) > 1 else [None] * POINTS)
        for row, meta in zip_longest(data, info):
            if not row or not meta or len(meta) != 8 or not str(row[0]).startswith(f'第 {meta[0]} 帧'):
                yield None, None, None
                continue
            frame, time, exposure, full, sat, model, serial, source = meta
            yield (frame, time, exposure, model, serial, source, full, sat), positions, row[1:]
    finally:
        book.close()


def _csv(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        rows = csv.reader(stream)
        if next(rows, None) != HEADER:
            raise ValueError('并非光谱 CSV，请排除标定表、对比表或其他表格')
        for _, group in groupby(rows, key=lambda row: row[0] if row else None):
            first = next(group)
            if len(first) != len(HEADER):
                yield None, None, None
                continue
            meta = first[:8]
            pixels, waves, values = [first[8]], [first[9]], [first[10]]
            damaged = False
            for row in group:
                if len(row) != len(HEADER) or row[:8] != meta:
                    damaged = True
                    continue
                if len(values) >= POINTS:
                    damaged = True
                    continue
                pixels.append(row[8])
                waves.append(row[9])
                values.append(row[10])
            yield meta, (pixels, waves), None if damaged else values


def _axis(positions):
    pixels, waves = positions
    if not 2 <= len(pixels) <= POINTS or len(pixels) != len(waves):
        raise ValueError('光谱长度不符，至少需要两个连续采样点')
    p = np.asarray(pixels, dtype=float)
    if p[0] < 1 or p[-1] > POINTS or not p[0].is_integer() or not np.all(np.diff(p) == 1):
        raise ValueError('像素编号应在 1–3648 内连续递增')
    if all(v in (None, '') for v in waves):
        if len(p) != POINTS:
            raise ValueError('无波长信息时必须提供完整 3648 像素')
        return p, False
    w = np.asarray(waves, dtype=float)
    delta = np.diff(w)
    if not np.all(np.isfinite(w) & (w > 0)) or not (np.all(delta > 0) or np.all(delta < 0)):
        raise ValueError('波长缺失或未严格递增/递减')
    return w, True


def read_measurement(path: Path, check):
    frames = _excel(path) if path.suffix.lower() == '.xlsx' else _csv(path)
    count = bad = 0
    identity = axis = previous = None
    sources = {'模拟': 'demo', '真机': 'device', 'device': 'device', 'demo': 'demo'}
    reason = '文件为空'
    try:
        for meta, positions, data in frames:
            check()
            if meta is None or data is None:
                reason = '光谱与帧信息缺失或不匹配'
                bad += 1
                continue
            number, _, ms, model, serial, origin, full, sat = meta
            try:
                if float(full) != 0 or float(sat) != 0:
                    raise ValueError('标记为饱和')
                exposure = float(ms)
                if not model or not serial or origin not in sources or not np.isfinite(exposure) or exposure <= 0:
                    raise ValueError('缺少有效的设备、来源或曝光信息')
                if positions is not previous:
                    new_axis, calibrated = _axis(positions)
                values = np.asarray(data, dtype=float)
                if (values.shape != new_axis.shape or not np.all((values >= 0) & (values < 65535))
                        or not np.all(values == np.floor(values))):
                    raise ValueError('强度缺失、饱和或数值无效')
            except (ValueError, TypeError, OverflowError) as exc:
                reason = f'第 {number} 帧：{exc}'
                bad += 1
                continue
            current = (str(model), str(serial), sources[origin], exposure)
            if identity and identity != current:
                raise ValueError(f'第 {number} 帧的设备、来源或曝光时间发生变化，请分开采集')
            if axis is None:
                identity, axis, has_wave = current, new_axis, calibrated
                total = np.zeros_like(axis)
            elif positions is not previous and (calibrated != has_wave or not np.array_equal(axis, new_axis)):
                raise ValueError(f'第 {number} 帧波长或采样范围发生变化')
            previous = positions
            total += values
            count += 1
    finally:
        frames.close()
    if not count:
        raise ValueError(f'没有有效帧（排除 {bad} 帧）：{reason}，请检查饱和或文件损坏')
    if axis[0] > axis[-1]:
        axis, total = axis[::-1], total[::-1]
    return Measurement(axis, has_wave, total / count, identity[:3], identity[3], count, bad)
