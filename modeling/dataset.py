"""Bottle-level dataset construction. A file, not a frame, is one repeat."""
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path
import json
import os
import re
import stat
from csv import Error as CSVError
from xml.etree.ElementTree import ParseError
from zipfile import BadZipFile

import numpy as np

from readers import read_measurement

DEC = r'[0-9]+(?:\.[0-9]+)?'
SAMPLE = re.compile(rf'([0-9]+)_A({DEC})_B({DEC})')
UNKNOWN = re.compile(r'unknown([0-9]+)')
ANGLE = re.compile(rf'3 (-?{DEC})_4 (-?{DEC})(?:_r([1-9][0-9]*))?')
SKIP = {'live.csv', '波长标定.csv', '波长校准误差.csv', '光谱强度对比.csv',
        'predictions.csv', 'report.xlsx', '浓度预测.csv'}


@dataclass
class Batch:
    x: np.ndarray
    y: np.ndarray
    spec: dict
    rows: list
    files: list
    notes: list
    model_id: str = ''

    def save(self, path):
        # Train exactly what the user reviewed, even if inputs change during review.
        meta = {k: v for k, v in vars(self).items() if k not in ('x', 'y')}
        np.savez(path, x=self.x, y=self.y, metadata=json.dumps(meta, allow_nan=False))

    @classmethod
    def load(cls, path):
        with np.load(path, allow_pickle=False) as data:
            return cls(data['x'], data['y'], **json.loads(data['metadata'].item()))


def angle_name(angle):
    return f'3 {angle[0]:g}_4 {angle[1]:g}'


def _link(path):
    attrs = path.lstat()
    return stat.S_ISLNK(attrs.st_mode) or getattr(attrs, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT


def _aux_table(path):
    if path.suffix.lower() != '.csv':
        return False
    with path.open('rb') as stream:
        header = stream.readline(256).removeprefix(b'\xef\xbb\xbf')
        return (header.startswith((b'pixel,wavelength_nm,current_intensity,',
                                   b'reference_nm,pixel,predicted_nm,residual_nm')) or
                (header.startswith(b'model,') and stream.readline(256).startswith(b'serial,')
                 and stream.readline(256).strip() == b'pixel,wavelength_nm'))


def _discover(items, check):
    paths, folders = set(), set()

    def fail(exc):
        raise exc

    for item in items:
        check()
        path = Path(item).resolve(strict=True)
        if path.is_file():
            if path.suffix.lower() not in ('.csv', '.xlsx'):
                raise ValueError(f'请选择 Excel (.xlsx) 或 CSV 光谱：{path}')
            paths.add(path)
        else:
            for root, dirs, names in os.walk(path, onerror=fail):
                check()
                base = Path(root)
                dirs[:] = [d for d in dirs if not d.startswith('.') and d != 'model_runs'
                           and not _link(base / d)]
                folders.add(base)
                for name in names:
                    if name.lower().endswith(('.csv', '.xlsx')) and not _link(base / name):
                        paths.add(base / name)
    return sorted(paths), folders


def _index(items, corrected, predicting, check, notes):
    paths, folders = _discover(items, check)
    groups = defaultdict(lambda: defaultdict(dict))
    samples = {}
    pattern = UNKNOWN if predicting else SAMPLE
    refs = {d for d in folders if d.name in ('dark', 'blank')}
    skipped = 0
    for path in paths:
        check()
        if path.name.startswith(('~$', '.')) or path.name.lower() in SKIP or _aux_table(path):
            skipped += 1
            continue
        base = path.parent
        if base.name in ('dark', 'blank'):
            if not corrected:
                continue
            refs.add(base)
        else:
            m = pattern.fullmatch(base.name)
            if not m:
                expected = 'unknown01' if predicting else '01_A0.10_B0.20'
                raise ValueError(f'样品目录缺少编号或标签，应形如 {expected}：{path}')
            key = int(m[1])
            if key in samples and samples[key][0] != base:
                raise ValueError(f'瓶号 {key} 重复：{samples[key][0]} 和 {base}')
            label = [] if predicting else [float(m[2]), float(m[3])]
            if sum(label) > 100:
                raise ValueError(f'A、B 浓度之和不能超过 100 wt%：{base}')
            samples[key] = (base, m[1], label)
        match = ANGLE.fullmatch(path.stem)
        if not match:
            raise ValueError(f'缺少角度或命名错误，应形如 3 0_4 45_r2.csv：{path}')
        angle = float(match[1]), float(match[2])
        if not np.isfinite(angle).all():
            raise ValueError(f'角度数字无效：{path}')
        repeat = int(match[3] or '1')
        entries = groups[base][angle]
        if repeat in entries:
            raise ValueError(f'同一角度重复序号冲突，请排除副本：{entries[repeat]} 和 {path}')
        entries[repeat] = path
    if skipped:
        notes.append(f'忽略 {skipped} 个非样品表格或临时文件')
    for folder in sorted(folders):
        if pattern.fullmatch(folder.name) and not groups[folder]:
            raise ValueError(f'没有光谱文件：{folder}')
    if not samples:
        raise ValueError('未找到样品光谱。请检查样品目录、文件名和导入范围。')
    return groups, [samples[k] for k in sorted(samples)], refs


def prepare(items, mode, check, progress, expected=None):
    if mode not in ('raw', 'corrected'):
        raise ValueError('处理方式无效')
    notes = []
    corrected = mode == 'corrected'
    groups, samples, refs = _index(items, corrected, expected is not None, check, notes)
    if expected:
        if expected['mode'] != mode:
            raise ValueError('处理方式与模型不匹配')
        angles = list(map(tuple, expected['angles']))
        exposure = dict(zip(angles, expected['exposure_ms'], strict=True))
        device, calibrated = tuple(expected['device']), expected['calibrated']
    else:
        angles = sorted({a for base, _, _ in samples for a in groups[base]})
        exposure, device, calibrated = {}, None, None

    def require(folder):
        missing = set(angles) - groups[folder].keys()
        extra = groups[folder].keys() - set(angles)
        if missing or extra:
            problem = '缺少' if missing else '多出'
            raise ValueError(f'{folder} {problem}角度：' + '、'.join(map(angle_name, sorted(missing or extra))))

    selected = {}
    for base, _, _ in samples:
        require(base)
        selected[base] = [base]
        if corrected:
            local = any(base / name in refs for name in ('dark', 'blank'))
            root = base if local else base.parent
            for name in ('dark', 'blank'):
                require(root / name)
                selected[base].append(root / name)
    paths = {p: a for folders in selected.values() for d in folders
             for a in angles for p in groups[d][a].values()}
    spectra, files = {}, []
    for i, (path, angle) in enumerate(paths.items()):
        check()
        progress(int(i * 90 / len(paths)), f'解析 {i+1}/{len(paths)} · {path.parent.name} / {path.name}')
        try:
            m = read_measurement(path, check)
        except (BadZipFile, ParseError, CSVError) as exc:
            raise ValueError(f'{path}：文件损坏或不是有效的光谱文件') from exc
        except (OSError, ValueError, TypeError, KeyError, IndexError) as exc:
            raise ValueError(f'{path}：{exc}') from exc
        if device is None:
            device, calibrated = m.device, m.calibrated
        if device[2] != m.device[2]:
            raise ValueError(f'模拟与真机数据不能混用：{path}')
        if calibrated != m.calibrated:
            raise ValueError(f'有波长和未标定文件不能混用：{path}')
        if device != m.device:
            raise ValueError(f'设备型号或序列号不符，要求 {device[0]} / {device[1]}：{path}')
        if exposure.setdefault(angle, m.exposure) != m.exposure:
            raise ValueError(f'{path}：曝光 {m.exposure:g} ms，角度 {angle_name(angle)} 要求 {exposure[angle]:g} ms')
        if m.rejected:
            notes.append(f'{path} 排除饱和或损坏帧 {m.rejected} 帧')
        files.append([str(path), m.frames, m.rejected, m.exposure])
        spectra[path] = m
    low = max(m.axis[0] for m in spectra.values())
    high = min(m.axis[-1] for m in spectra.values())
    if expected:
        axis = np.asarray(expected['axis'])
        for path, m in spectra.items():
            if m.axis[0] > axis[0] or m.axis[-1] < axis[-1]:
                raise ValueError(f'{path}：波段不足，模型要求覆盖 {axis[0]:.8g}–{axis[-1]:.8g} nm')
    else:
        # Keep actual sampling points inside the intersection. No extrapolation.
        axis = max((m.axis[(m.axis >= low) & (m.axis <= high)] for m in spectra.values()), key=len)
        if axis.size < 2:
            raise ValueError('共同波段不足两个采样点，请检查各文件的波长范围')
    if not calibrated:
        notes.append('未标定波长，按同一设备的完整 3648 像素处理')
    elif any(not np.array_equal(axis, m.axis) for m in spectra.values()):
        notes.append('已在共同覆盖范围内插值对齐，未向范围外推算')
    spec = dict(mode=mode, angles=list(map(list, angles)), exposure_ms=[exposure[a] for a in angles],
                device=list(device), calibrated=calibrated, axis=axis.tolist())

    def average(folder, angle):
        values = np.zeros_like(axis, dtype=float)
        repeats = groups[folder][angle].values()
        for path in repeats:
            m = spectra[path]
            values += np.interp(axis, m.axis, m.intensity)
        return values / len(repeats)

    x, y, rows = [], [], []
    for base, number, label in samples:
        check()
        pieces = []
        for angle in angles:
            value = average(base, angle)
            if corrected:
                _, dark, blank = selected[base]
                background = average(dark, angle)
                denom = average(blank, angle) - background
                if np.any(denom <= 0):
                    raise ValueError(f'{base.name} · {angle_name(angle)}：空白液减挡光有 {np.sum(denom <= 0)} 个非正点，请重查参考光谱')
                value = (value - background) / denom
            pieces.append(value)
        x.append(np.concatenate(pieces))
        y.append(label)
        measurements = [spectra[p] for a in angles for p in groups[base][a].values()]
        bad = sum(m.rejected for m in measurements)
        state = f'{sum(m.frames for m in measurements)} 有效帧' + (f'，排除 {bad} 帧' if bad else '')
        rows.append([('unknown' if expected else '') + number, *label, len(angles), state])
    if not np.all(np.isfinite(x)):
        raise ValueError('处理后的强度含无效数值，请检查原始数据和参考光谱')
    return Batch(np.array(x), np.array(y), spec, rows, files, notes)
