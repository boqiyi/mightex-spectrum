"""Offline worker. One isolated Win32 job directory per modal session."""
import os
from pathlib import Path
import sys
import time
from zipfile import BadZipFile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # -I deliberately excludes both the cwd and PYTHONPATH
ROOT = HERE.parent / 'model_runs'
PROTOCOL = 'spectra-v1'


class Cancelled(Exception):
    pass


def record(*fields):
    return '\t'.join(str(v).replace('\t', ' ').replace('\n', ' ').replace('\r', ' ') for v in fields) + '\n'


def specification(spec):
    from dataset import angle_name
    lo, hi = spec['axis'][0], spec['axis'][-1]
    exposure = '，'.join(f'{angle_name(a)}：{e:g}' for a, e in zip(spec['angles'], spec['exposure_ms']))
    return ' · '.join(['模拟' if spec['device'][2] == 'demo' else '真机', *spec['device'][:2],
                      '原始光谱' if spec['mode'] == 'raw' else '校正光谱',
                      f'{lo:.8g}–{hi:.8g} ' + ('nm' if spec['calibrated'] else '像素'),
                      f'{len(spec["axis"])} 点 × {len(spec["angles"])} 角度', '曝光 (ms) ' + exposure])


def summary(cfg):
    from training import describe, NAMES
    status = '达标' if cfg['passed'] else '未达标 · 仅供试验'
    label = f'{cfg["run"]}  |  {NAMES[cfg["algorithm"]]}  |  {status}'
    if cfg['spec']['device'][2] == 'demo':
        label += '  |  模拟'
    lo, hi = cfg['train_range']
    details = [specification(cfg['spec']), f'训练范围：A {lo[0]:g}–{hi[0]:g}、B {lo[1]:g}–{hi[1]:g} wt%',
               f'最佳第 {cfg["best_round"]} 轮 {cfg["parameters"]}，{cfg["stop"]}']
    details.extend(f'{name}（{s["n"]} 瓶）：{describe(s)}' for name, s in cfg['scores'].items())
    details.extend(cfg['reasons'])
    return label, '  |  '.join(details)


class Job:
    def __init__(self, directory):
        self.directory = directory
        self.snapshot = directory / 'preview.npz'
        self.last = 0.

    def check(self):
        if (self.directory / 'cancel').exists():
            raise Cancelled()

    def send(self, name, value):
        temp = self.directory / (name + '.tmp')
        temp.write_text(value, encoding='utf-8', newline='\n')
        for i in range(10):
            try:
                temp.replace(self.directory / name)
                break
            except PermissionError:
                if i == 9:
                    raise
                time.sleep(.02)

    def progress(self, percent, text):
        if text.startswith('解析') and time.monotonic() - self.last < .12:
            return
        self.last = time.monotonic()
        self.send('progress.tsv', record(percent, text))

    def ask(self, current, text):
        answer = self.directory / 'answer'
        answer.unlink(missing_ok=True)
        self.send('question', f'第 {current} 轮验证结果（MAE 单位：浓度百分点）\n{text}\n\n继续尝试下一轮？选“否”将用最佳候选完成独立测试及保存。')
        while not answer.exists():
            self.check()
            time.sleep(.12)
        return answer.read_text(encoding='utf-8').strip() == 'yes'

    def execute(self):
        self.check()
        lines = (self.directory / 'request.tsv').read_text(encoding='utf-8-sig').splitlines()
        version, action = lines[0].split('\t')
        if version != PROTOCOL:
            raise ValueError('任务版本不兼容，请更新程序和模型模块')
        opts, items = {}, []
        for line in lines[1:]:
            key, value = line.split('\t', 1)
            if key == 'path':
                items.append(value)
            else:
                opts[key] = value
        from dataset import Batch, prepare
        from training import train, settings
        import weights
        if action == 'history':
            result = []
            if ROOT.exists():
                for path in sorted(ROOT.iterdir(), reverse=True):
                    self.check()
                    if weights.RUN_ID.fullmatch(path.name):
                        try:
                            cfg = weights.load(ROOT, path.name, metadata_only=True)
                            result.append(record('model', path.name, *summary(cfg), int(cfg['passed'])))
                        except (KeyError, ValueError, TypeError, OSError, IndexError):
                            result.append(record('message', path.name + '：模型文件缺失或不兼容'))
            return ''.join(result) or record('message', '尚无历史模型，请先在“模型训练”页训练。')
        if action == 'preview':
            self.snapshot.unlink(missing_ok=True)
            run = opts.get('run', '')
            spec = weights.load(ROOT, run, metadata_only=True)['spec'] if run else None
            batch = prepare(items, spec['mode'] if spec else opts['mode'], self.check, self.progress, spec)
            self.check()
            batch.model_id = run
            batch.save(self.snapshot)
            result = [record('message', f'{len(batch.rows)} 瓶、{len(batch.files)} 个文件 · ' + specification(batch.spec))]
            result.extend(record('message', n) for n in batch.notes)
            for row in batch.rows:
                result.append(record('row', row[0], '—', '—', *row[1:]) if run else record('row', *row))
            return ''.join(result)
        batch = Batch.load(self.snapshot)
        self.check()
        if action == 'train' and not batch.model_id:
            cfg = train(batch, settings(opts), ROOT, self.check, self.progress, self.ask)
            return record('saved', cfg['run']) + ''.join(record('message', s) for s in summary(cfg))
        if action == 'predict' and batch.model_id:
            from report import write_csv
            self.progress(35, '校验历史模型并计算 A、B 浓度')
            cfg, params = weights.load(ROOT, opts['run'])
            rows = weights.estimate(batch, cfg, params, opts['trial'] == '1')
            self.check()
            headers = ['未知样品', 'A (wt%)', 'B (wt%)', '角度数', '状态', '模型编号']
            write_csv(self.directory / 'export.csv', headers, [r + [cfg['run']] for r in rows])
            return record('message', '预测完成。单位 wt%，超出训练范围的结果未截断。') + ''.join(
                record('row', k, f'{a:.9g}', f'{b:.9g}', n, state) for k, a, b, n, state in rows)
        raise ValueError('任务或预览不匹配，请重新检查')

    def run(self):
        try:
            body = self.execute()
            result = record(PROTOCOL, 'ok') + body
        except Cancelled:
            result = record(PROTOCOL, 'cancelled') + record('message', '任务已取消。')
        except ImportError as exc:
            result = record(PROTOCOL, 'error') + record('message', f'Python 依赖缺失或无法加载：{exc}。请参阅使用说明。')
        except Exception as exc:
            detail = 'Excel 文件损坏或格式无效' if isinstance(exc, BadZipFile) else str(exc)
            result = record(PROTOCOL, 'error') + record('message', f'无法完成：{detail or type(exc).__name__}')
        self.send('result.tsv', result)


if __name__ == '__main__':
    os.environ.update(MPLBACKEND='Agg', OMP_NUM_THREADS='1', OPENBLAS_NUM_THREADS='1', MKL_NUM_THREADS='1')
    Job(Path(sys.argv[1]).resolve(strict=True)).run()
