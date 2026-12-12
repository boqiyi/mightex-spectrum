"""Fixed bottle split and validation-only search, followed by one held-out evaluation."""
from datetime import datetime
from itertools import chain
from pathlib import Path
from tempfile import TemporaryDirectory
from uuid import uuid4
import time
import warnings

import numpy as np

import weights

SEED = 42
NAMES = {'pls': '偏最小二乘 PLS', 'ridge': '岭回归 Ridge', 'svr': '支持向量 SVR', 'forest': '随机森林'}
PARTS = ('训练集', '验证集', '测试集')


def settings(options):
    algo, criterion = options['algorithm'], options['criterion']
    if algo not in ('auto', *NAMES) or criterion not in ('mae', 'r2', 'both'):
        raise ValueError('请选择训练方式和达标标准')

    if options.get('retry') not in ('auto', 'manual'):
        raise ValueError('请选择重训方式')

    def number(key, label, low, high, integer=False):
        try:
            value = (int if integer else float)(options.get(key, ''))
            if low <= value <= high:
                return value
        except (ValueError, TypeError):
            pass
        raise ValueError(f'请填写{label}（{low} 至 {high}' + (' 的整数）' if integer else '）'))

    limit = None if criterion == 'r2' else [number(k, k + ' 平均误差上限（浓度百分点）', 0, 100) for k in 'AB']
    r2 = None if criterion == 'mae' else number('r2', 'R² 门槛', -100, 1)
    rounds = number('rounds', '最大轮数', 1, 100, True)
    first = None
    if algo != 'auto' and options.get('parameter', '').strip():
        first = number('parameter', '首轮参数', 1 if algo in ('pls', 'forest') else 1e-10,
                       1000 if algo in ('pls', 'forest') else 1e10, algo in ('pls', 'forest'))
    return dict(algorithm=algo, criterion=criterion, limit=limit, r2=r2,
                rounds=rounds, manual=options['retry'] == 'manual', first=first)


def split(y):
    n = len(y)
    if n < 2:
        raise ValueError('至少需要两瓶独立配制、浓度不同的样品才能试训练')
    # Largest remainder. Ties favor training, then validation. Reserve two for fitting.
    counts = [n * r // 10 for r in (7, 2, 1)]
    for j in sorted(range(3), key=lambda i: -(n * (7, 2, 1)[i] % 10))[:n - sum(counts)]:
        counts[j] += 1
    if n == 2:
        counts = [2, 0, 0]
    order = np.random.default_rng(SEED).permutation(n)
    for j, name in enumerate('AB'):
        if np.ptp(y[:, j]) == 0:
            raise ValueError(f'{name} 浓度没有变化，请补充不同 {name} 浓度的独立样品')
    # Reserve a distinct pair before allocating validation/test; no model scores used.
    for i in range(n):
        different = np.flatnonzero(np.all(y[order] != y[order[i]], axis=1))
        if different.size:
            if np.any(np.ptp(y[order[:counts[0]]], axis=0) == 0):
                a, b = order[i], order[different[0]]
                order = np.r_[a, b, order[(order != a) & (order != b)]]
            break
    return np.split(order, [counts[0], counts[0] + counts[1]])


def metrics(y, pred):
    scores = {'n': len(y), 'mae': [None, None], 'r2': [None, None]}
    if len(y):
        err = y - pred
        scores['mae'] = np.mean(np.abs(err), axis=0).tolist()
        for j in range(2):
            if len(y) >= 2 and np.ptp(y[:, j]) > 0:
                ss = np.sum((y[:, j] - y[:, j].mean())**2)
                value = 1 - np.sum(err[:, j]**2) / ss
                if np.isfinite(value):
                    scores['r2'][j] = float(value)
    return scores


def failures(score, opts):
    reasons = []
    if score['n'] < 2:
        reasons.append('少于两瓶，无法可靠评估')
    for j, key in enumerate('AB'):
        mae, r2 = score['mae'][j], score['r2'][j]
        if opts['limit'] is not None and (mae is None or mae > opts['limit'][j]):
            reasons.append(f'{key} MAE ' + ('无法评估' if mae is None else '超过上限'))
        if opts['r2'] is not None and (r2 is None or r2 < opts['r2']):
            reasons.append(f'{key} R² ' + ('无法评估' if r2 is None else '低于门槛'))
    return reasons


def rank(score, opts):
    missing = float('inf')
    mae = [m if m is not None else missing for m in score['mae']]
    r2 = sum(-v if v is not None else missing for v in score['r2']) / 2
    failed = bool(failures(score, opts))
    if opts['criterion'] == 'mae':
        return failed, sum(mae) / 2
    if opts['criterion'] == 'r2':
        return failed, r2, sum(mae) / 2
    relative = [m / cap if cap else (missing if m else 0.) for m, cap in zip(mae, opts['limit'])]
    return failed, sum(relative) / 2, r2, sum(mae) / 2


def fmt(value):
    return '无法评估' if value is None else f'{value:.6g}'


def describe(score):
    return '；'.join(f'{key} MAE {fmt(score["mae"][j])}，R² {fmt(score["r2"][j])}' for j, key in enumerate('AB'))


def _grid(kind, x, first):
    if kind == 'pls':
        maximum = min(len(x) - 1, x.shape[1])
        if first and first > maximum:
            raise ValueError(f'当前训练集 PLS 成分数最多为 {maximum}')
        key, params = 'n_components', range(1, min(100, maximum) + 1)
    elif kind == 'ridge':
        key, params = 'alpha', [1., 10., .1, 100., .01, 1000., .001, 10000., .0001, 100000.]
    elif kind == 'svr':
        key, params = 'C', [1., 10., .1, 100., .01, 1000., .001, 10000.]
    else:
        key, params = 'n_estimators', [64, 128, 192, 256, 320, 384, 448, 512]
    return [{key: v} for v in dict.fromkeys(chain([first] if first else [], params))]


def _fit(kind, param, x, y):
    from sklearn.cross_decomposition import PLSRegression
    from sklearn.ensemble import RandomForestRegressor
    from sklearn.linear_model import Ridge
    from sklearn.multioutput import MultiOutputRegressor
    from sklearn.pipeline import make_pipeline
    from sklearn.preprocessing import StandardScaler
    from sklearn.svm import SVR
    if kind == 'pls':
        model = PLSRegression(**param, scale=True)
    elif kind == 'forest':
        model = RandomForestRegressor(**param, random_state=SEED, n_jobs=1)
    else:
        reg = Ridge(**param) if kind == 'ridge' else MultiOutputRegressor(SVR(**param, epsilon=.001))
        model = make_pipeline(StandardScaler(), reg)
    return model.fit(x, y)


def search(batch, parts, opts, check, progress, ask):
    train, val, _ = parts
    x, y = batch.x[train], batch.y[train]
    if not np.any(np.ptp(x, axis=0)):
        raise ValueError('各瓶训练光谱完全相同，请检查文件、标签和波段')
    kinds = list(NAMES) if opts['algorithm'] == 'auto' else [opts['algorithm']]
    grid = {k: _grid(k, x, opts['first']) for k in kinds}
    rounds = min(opts['rounds'], max(map(len, grid.values()))) if len(val) else 1
    best, history = None, []
    for i in range(rounds):
        for j, kind in enumerate(kinds):
            if i >= len(grid[kind]):
                continue
            check()
            param = grid[kind][i]
            fraction = int(82 * (i + j / len(kinds)) / rounds)
            title = f'第 {i+1}/{rounds} 轮 · {NAMES[kind]} · {param}'
            progress(fraction, title)
            entry = dict(round=i+1, algorithm=kind, parameters=param)
            history.append(entry)
            try:
                with warnings.catch_warnings(record=True) as caught:
                    fitted = _fit(kind, param, x, y)
                    check()
                    data = weights.extract(kind, fitted)
                    # Verify numeric export on train only, never peek at test predictions.
                    if not np.allclose(fitted.predict(x), weights.predict(kind, data, x), atol=1e-9, rtol=1e-8):
                        raise ValueError('数值模型导出一致性检查失败')
                    prediction = weights.predict(kind, data, batch.x[val]) if len(val) else np.empty((0, 2))
                    score = metrics(batch.y[val], prediction)
                    entry.update(validation=score, reasons=failures(score, opts),
                                 warnings=[str(w.message) for w in caught])
            except (ValueError, ArithmeticError, np.linalg.LinAlgError) as exc:
                entry['error'] = str(exc)
                continue
            if best is None or rank(score, opts) < rank(best[0]['validation'], opts):
                best = entry, data
            progress(fraction, title + ' · 验证：' + describe(score))
        check()
        if best and not best[0]['reasons']:
            stop = '验证集达标'
            break
        if i+1 == rounds:
            stop = ('没有验证集，仅试训练一轮' if not len(val) else
                    '达到轮数上限' if rounds == opts['rounds'] else '没有新参数')
            break
        if opts['manual']:
            summary = '\n'.join(NAMES[h['algorithm']] + '：' + (h['error'] if 'error' in h else describe(h['validation']))
                                for h in history if h['round'] == i+1)
            if not ask(i+1, summary):
                stop = '用户停止重训'
                break
    if best is None:
        raise ValueError('没有可用候选：' + history[-1]['error'])
    return *best, history, stop


def train(batch, opts, root: Path, check, progress, ask):
    start = time.monotonic()
    progress(1, '正在加载本地模型库')
    import sklearn
    from threadpoolctl import threadpool_limits
    from report import publish
    parts = split(batch.y)
    check()
    with threadpool_limits(limits=1):
        best, data, history, stop = search(batch, parts, opts, check, progress, ask)
        check()
        progress(84, '候选已确定，进行一次独立测试')
        output = np.empty_like(batch.y)
        scores = {}
        for name, indices in zip(PARTS, parts):
            if len(indices):
                output[indices] = weights.predict(best['algorithm'], data, batch.x[indices])
            scores[name] = metrics(batch.y[indices], output[indices])
    issues = [name + '：' + '，'.join(failures(scores[name], opts)) for name in PARTS[1:]
              if failures(scores[name], opts)]
    train_y = batch.y[parts[0]]
    run = datetime.now().strftime('%Y%m%d_%H%M%S_') + uuid4().hex[:12]
    config = dict(version=weights.VERSION, run=run, sklearn=sklearn.__version__, seed=SEED,
                  spec=batch.spec, settings=opts, algorithm=best['algorithm'], parameters=best['parameters'],
                  best_round=best['round'], history=history, stop=stop, scores=scores,
                  passed=not issues, reasons=issues, unit='wt%', notes=batch.notes,
                  train_range=[train_y.min(axis=0).tolist(), train_y.max(axis=0).tolist()],
                  split={name: [batch.rows[i][0] for i in ix] for name, ix in zip(PARTS, parts)})
    check()
    root.mkdir(exist_ok=True, parents=True)
    progress(88, '保存模型及逐瓶评估')
    # Same-volume publish: interrupted/incomplete folders are never listed as models.
    with TemporaryDirectory(dir=root, prefix='.building-') as temp:
        path = Path(temp) / run
        path.mkdir()
        weights.save(path, config, data)
        check()
        progress(92, '生成 Excel 评估报告和图表')
        publish(path, batch, parts, output, config, start, check)
        check()
        path.rename(root / run)
    return config
