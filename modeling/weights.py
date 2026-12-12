"""Versioned, non-executable weights; never unpickle a model from disk."""
import hashlib
import json
import re

import numpy as np

VERSION = 1
RUN_ID = re.compile(r'[0-9]{8}_[0-9]{6}_[a-f0-9]{12}')


def write_json(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2), encoding='utf-8')


def _hash(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save(path, config, weights):
    model = path / 'model'
    model.mkdir()
    np.savez_compressed(model / 'weights.npz', **weights)
    write_json(path / 'training_config.json', config)
    write_json(model / 'manifest.json', dict(version=VERSION,
               weights=_hash(model / 'weights.npz'), config=_hash(path / 'training_config.json')))


def load(root, run, metadata_only=False):
    if not RUN_ID.fullmatch(run):
        raise ValueError('模型编号无效')
    path = root / run
    model = path / 'model'
    manifest = json.loads((model / 'manifest.json').read_text(encoding='utf-8'))
    cfg_file, weights = path / 'training_config.json', model / 'weights.npz'
    if (manifest['version'] != VERSION or manifest['config'] != _hash(cfg_file)
            or not weights.is_file() or (not metadata_only and manifest['weights'] != _hash(weights))):
        raise ValueError('模型版本或文件校验失败，请恢复原始模型目录')
    config = json.loads(cfg_file.read_text(encoding='utf-8'))
    if config['version'] != VERSION or config['run'] != run:
        raise ValueError('模型编号或版本不一致')
    if metadata_only:
        return config
    with np.load(weights, allow_pickle=False) as arrays:
        return config, dict(arrays)


def extract(kind, estimator):
    if kind == 'pls':
        return dict(mean=estimator._x_mean, coef=estimator.coef_, bias=estimator.intercept_)
    if kind == 'forest':
        forest = {}
        for i, tree in enumerate(estimator.estimators_):
            t = tree.tree_
            forest[f'tree{i}'] = np.column_stack((t.children_left, t.children_right,
                                                  t.feature, t.threshold, t.value[:, :, 0]))
        return forest
    scaler, fit = estimator.steps[0][1], estimator.steps[1][1]
    weights = dict(mean=scaler.mean_, scale=scaler.scale_)
    if kind == 'ridge':
        weights.update(coef=fit.coef_, bias=fit.intercept_)
    else:
        for i, svr in enumerate(fit.estimators_):
            weights[f'sv{i}'] = svr.support_vectors_
            weights[f'dual{i}'] = svr.dual_coef_[0]
            weights[f'kernel{i}'] = [svr._gamma, svr.intercept_[0]]
    return weights


def _forest(x, weights):
    # sklearn converts input features to float32 before comparing against double thresholds.
    x = x.astype(np.float32)
    total = np.zeros((len(x), 2))
    for tree in weights.values():
        for i, sample in enumerate(x):
            node = 0
            for _ in range(len(tree)):
                left, right, feature, threshold, a, b = tree[node]
                if left == -1:
                    total[i] += (a, b)
                    break
                node = int(left if float(sample[int(feature)]) <= threshold else right)
            else:
                raise ValueError('模型树结构损坏')
    return total / len(weights)


def predict(kind, weights, x):
    if kind == 'forest':
        y = _forest(x, weights)
    elif kind in ('ridge', 'pls', 'svr'):
        x = (x - weights['mean']) / weights.get('scale', 1.)
        if kind == 'svr':
            from scipy.spatial.distance import cdist
            y = np.empty((len(x), 2))
            for i in range(2):
                gamma, bias = weights[f'kernel{i}']
                dist = cdist(x, weights[f'sv{i}'], metric='sqeuclidean')
                y[:, i] = np.exp(-gamma * dist) @ weights[f'dual{i}'] + bias
        else:
            y = x @ weights['coef'].T + weights['bias']
    else:
        raise ValueError('不支持此模型类型')
    if y.shape != (len(x), 2) or not np.isfinite(y).all():
        raise ValueError('模型输出无效，请检查输入或模型文件')
    return y


def estimate(batch, config, weights, allow_trial):
    if not config['passed'] and not allow_trial:
        raise ValueError('未达标模型仅限试验，请先确认')
    if config['spec'] != batch.spec or batch.model_id != config['run']:
        raise ValueError('模型与预览数据不一致，请重新检查')
    result = predict(config['algorithm'], weights, batch.x)
    low, high = config['train_range']
    rows = []
    for row, pair in zip(batch.rows, result, strict=True):
        status = [k + ' 超出训练范围' for k, v, lo, hi in zip('AB', pair, low, high) if not lo <= v <= hi]
        if not config['passed']:
            status.append('未达标 · 仅试验')
        if config['spec']['device'][2] == 'demo':
            status.append('模拟数据')
        rows.append([row[0], *pair.tolist(), row[-2], '；'.join(status) or '正常'])
    return rows
