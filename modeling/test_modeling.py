"""Offline tests: all measurements, reports and task files live under a temporary root."""
import csv
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time
import unittest
from unittest.mock import patch

import numpy as np
from openpyxl import load_workbook

from dataset import Batch, prepare
from readers import HEADER, POINTS, read_measurement
import training as tr
import weights
import worker


def noop(*args):
    pass


def spectrum(folder, values, *, name='3 0_4 0', waves=(401, 402, 403), exposure=10,
             source='demo', serial='S1', flags=(), pixel=1):
    folder.mkdir(exist_ok=True, parents=True)
    path = folder / (name + '.csv')
    with path.open('w', newline='', encoding='utf-8-sig') as stream:
        out = csv.writer(stream)
        out.writerow(HEADER)
        for frame, data in enumerate(values, 1):
            meta = [frame, '2026-01-01 12:00:00', exposure, 'Demo', serial, source,
                    0, flags[frame-1] if flags else 0]
            for index, (wave, value) in enumerate(zip(waves, data, strict=True), pixel):
                out.writerow([*meta, index, wave, value])
    return path


def options(**kwargs):
    values = dict(algorithm='auto', criterion='both', A='0.0', B='0.0', r2='1',
                  rounds='3', retry='auto', parameter='')
    return tr.settings(values | kwargs)


class Files(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory(prefix='光谱 测试')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.a = self.root / '01_A0.10_B0.20'
        self.b = self.root / '02_A0.20_B0.10'
        self.data = [[10, 20, 30]]

    def read(self, *items, mode='raw', spec=None):
        return prepare(items or [self.root], mode, noop, noop, spec)

    def test_repeat_average_and_exclusion(self):
        path = spectrum(self.a, [[9, 19, 29], [11, 21, 31], [9]*3, ['bad']*3, [65535]*3],
                        flags=[0, 0, 1, 0, 0])
        second = spectrum(self.a, [[40, 50, 60]], name='3 0_4 0_r2')
        spectrum(self.b, self.data, name='bad')
        data = self.read(path, second, path)
        self.assertEqual(len(data.files), 2)
        self.assertEqual(data.files[0][1:3], [2, 3])
        np.testing.assert_equal(data.x, [[25, 35, 45]])
        np.testing.assert_equal(data.y, [[.1, .2]])
        self.assertEqual(len(self.read(path).files), 1)
        with self.assertRaisesRegex(ValueError, '角度'):
            self.read()
        cache = self.root / 'preview.npz'
        data.save(cache)
        self.assertEqual(data.spec, Batch.load(cache).spec)
        np.testing.assert_equal(Batch.load(cache).x, data.x)

    def test_invalid_then_valid_and_mismatching_exposures(self):
        path = spectrum(self.a, [[0]*3, *self.data, [1]*3], flags=[1, 0, 0])
        contents = path.read_text(encoding='utf-8-sig').splitlines()
        contents[1:4] = [s.replace(',10,Demo', ',18,Demo') for s in contents[1:4]]
        changed = [s.replace(',10,Demo', ',30,Demo') for s in contents[7:]]
        path.write_text('\n'.join(contents[:7]+changed), encoding='utf8')
        with self.assertRaisesRegex(ValueError, '第 3 帧'):
            read_measurement(path, noop)
        changed[1] = changed[1].replace(',402,', ',,')
        path.write_text('\n'.join(contents[:7]+changed), encoding='utf8')
        m = read_measurement(path, noop)
        self.assertEqual((m.frames, m.rejected, m.exposure), (1, 2, 10))

    def test_range_and_interpolation(self):
        spectrum(self.a, self.data)
        spectrum(self.b, self.data, waves=[403.5, 402.5, 401.5], pixel=200)
        d = self.read()
        np.testing.assert_equal(d.spec['axis'], [402, 403])
        np.testing.assert_equal(d.x, [[20, 30], [25, 15]])
        spectrum(self.b, self.data, waves=[503, 502, 501])
        with self.assertRaisesRegex(ValueError, '共同波段'):
            self.read()

    def test_pixels(self):
        pix = dict(values=[range(POINTS)], waves=[None]*POINTS)
        spectrum(self.a, **pix)
        self.assertFalse(self.read().spec['calibrated'])
        spectrum(self.b, **pix, serial='Other')
        with self.assertRaisesRegex(ValueError, '序列号'):
            self.read()
        spectrum(self.b, self.data)
        with self.assertRaisesRegex(ValueError, '未标定'):
            self.read()
        spectrum(self.b, self.data, waves=['']*3)
        with self.assertRaisesRegex(ValueError, '完整 3648'):
            self.read()

    def test_references(self):
        spectrum(self.a, self.data)
        spectrum(self.b, self.data)
        spectrum(self.root/'dark', [[5]*3])
        spectrum(self.root/'blank', [[55]*3])
        np.testing.assert_allclose(self.read(mode='corrected').x, [[.1, .3, .5]]*2)
        spectrum(self.b/'dark', [[0]*3])
        with self.assertRaisesRegex(ValueError, 'blank'):
            self.read(mode='corrected')
        spectrum(self.b/'blank', [[30]*3])
        np.testing.assert_allclose(self.read(mode='corrected').x[1], [1/3, 2/3, 1])
        spectrum(self.b/'blank', [[0]*3])
        with self.assertRaisesRegex(ValueError, '非正点'):
            self.read(mode='corrected')
        self.assertEqual(len(self.read().files), 2)

    def test_angles_labels_and_conflicts(self):
        spectrum(self.a, self.data)
        spectrum(self.b, self.data)
        spectrum(self.a, self.data, name='3 -10_4 22.5', exposure=1)
        with self.assertRaisesRegex(ValueError, '缺少角度'):
            self.read()
        spectrum(self.b, self.data, name='3 -10_4 22.5', exposure=1)
        self.assertEqual(self.read().spec['exposure_ms'], [1, 10])
        for kwargs, message in [({'exposure': 3}, '曝光'), ({'source': 'device'}, '模拟'),
                                 ({'flags': [1]}, '没有有效帧')]:
            spectrum(self.b, self.data, **kwargs)
            with self.assertRaisesRegex(ValueError, message):
                self.read()
        for folder, message in [('1_A0_B0', '重复'), ('test', '标签'), ('03_A90_B90', '100')]:
            path = spectrum(self.root/folder, self.data)
            with self.assertRaisesRegex(ValueError, message):
                self.read(self.a, path)
        with self.assertRaisesRegex(ValueError, '冲突'):
            self.read(self.a, spectrum(self.a, self.data, name='3 0_4 0_r1'))

    def test_missing_corrupt_and_auxiliary(self):
        self.a.mkdir()
        with self.assertRaisesRegex(ValueError, '没有光谱'):
            self.read()
        spectrum(self.a, self.data)
        (self.a/'~$3 0_4 45.xlsx').touch()
        (self.root/'标定表.csv').write_text('model,A\nserial,S1\npixel,wavelength_nm\n', encoding='utf8')
        (self.root/'对比.csv').write_text('pixel,wavelength_nm,current_intensity,reference', encoding='utf8')
        self.assertIn('忽略 3', self.read().notes[0])
        (self.a/'3 0_4 45.xlsx').write_bytes(b'bad')
        with self.assertRaisesRegex(ValueError, '45.xlsx'):
            self.read()
        with self.assertRaises(FileNotFoundError):
            self.read(self.root/'lost.csv')

    def test_prediction_checks(self):
        spectrum(self.a, self.data)
        spec = self.read().spec
        unknown = self.root / 'unknown01'
        spectrum(unknown, self.data)
        self.assertEqual(self.read(unknown, spec=spec).spec, spec)
        for kwargs, message in [({'waves': [401.1, 402, 403]}, '不足'),
                                ({'exposure': 3}, '曝光'), ({'source': 'device'}, '混用'),
                                ({'name': '3 0_4 45'}, '多出')]:
            spectrum(unknown, self.data, **kwargs)
            with self.assertRaisesRegex(ValueError, message):
                self.read(unknown, spec=spec)


class Models(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory(prefix='模型 测试')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.runs = self.root/'model_runs'
        rng = np.random.default_rng(90)
        for i in range(1, 31):
            folder = self.root/'实验'/f'{i:02}_A0.{i:02}_B0.{(i*9)%31:02}'
            for angle in (0, 45):
                signal = rng.integers(10, 100, 16) + np.arange(16)*i + angle
                spectrum(folder, [signal, signal+2], waves=range(400, 416), name=f'3 0_4 {angle}')
        self.data = prepare([self.root/'实验'], 'raw', noop, noop)

    def test_splits_and_thresholds(self):
        parts = tr.split(self.data.y)
        self.assertEqual(list(map(len, parts)), [21, 6, 3])
        np.testing.assert_equal(sorted(np.concatenate(parts)), np.arange(30))
        for n in range(2, 31):
            a, b = tr.split(self.data.y[:n]), tr.split(self.data.y[:n])
            self.assertGreaterEqual(len(a[0]), 2)
            np.testing.assert_equal(np.concatenate(a), np.concatenate(b))
        with self.assertRaisesRegex(ValueError, 'B 浓度'):
            tr.split(np.array([[0., 1.], [1., 1.]]))
        with self.assertRaisesRegex(ValueError, '平均误差'):
            options(A='')
        with self.assertRaisesRegex(ValueError, '重训'):
            options(retry='invalid')
        score = dict(n=4, mae=[.01, .02], r2=[.95, .96])
        for criterion in ['mae', 'r2', 'both']:
            opts = options(criterion=criterion, A='0.01', B='0.03', r2='0.95')
            self.assertFalse(tr.failures(score, opts))
            self.assertLess(tr.rank(score, opts), tr.rank(dict(n=3, mae=[.015,.09], r2=[.92,.8]), opts))
        self.assertTrue(tr.failures(score, options(criterion='mae', A='.03', B='.01')))
        self.assertTrue(tr.failures(score, options(criterion='r2', r2='.96')))
        single = tr.metrics(self.data.y[:1], self.data.y[:1])
        self.assertEqual(single['r2'], [None, None])
        self.assertTrue(tr.failures(single, options(criterion='mae')))

    def test_four_estimator_roundtrips(self):
        train, val, test = tr.split(self.data.y)
        for kind in tr.NAMES:
            with self.subTest(kind=kind):
                cfg = tr.train(self.data, options(algorithm=kind, criterion='mae', A='1', B='1'),
                               self.runs, noop, noop, noop)
                self.assertTrue(cfg['passed'])
                self.assertEqual(len(cfg['history']), 1)
                fit = tr._fit(kind, cfg['parameters'], self.data.x[train], self.data.y[train])
                loaded, params = weights.load(self.runs, cfg['run'])
                self.assertEqual(loaded, cfg)
                np.testing.assert_allclose(weights.predict(kind, params, self.data.x[test]),
                                           fit.predict(self.data.x[test]), rtol=1e-8, atol=1e-9)
                folder = self.runs/cfg['run']
                book = load_workbook(folder/'report.xlsx', read_only=True)
                self.assertEqual(len(book.sheetnames), 5)
                self.assertEqual(book['逐瓶结果'].max_row, 31)
                book.close()
                self.assertEqual(len(list((folder/'figures').glob('*.png'))), 2)
                self.assertTrue((folder/'training.log').is_file())
                self.assertEqual(len((folder/'predictions.csv').read_text(encoding='utf-8-sig').splitlines()), 31)
        self.assertEqual(len(list(self.runs.iterdir())), 4)

    def test_manual_and_auto_search(self):
        questions = []
        parts = tr.split(self.data.y)
        opts = options(algorithm='ridge', parameter='7', retry='manual')
        best, _, hist, stop = tr.search(self.data, parts, opts, noop, noop,
                                        lambda i, msg: questions.append(i) or i < 2)
        self.assertEqual(questions, [1, 2])
        self.assertEqual([h['parameters']['alpha'] for h in hist], [7., 1.])
        self.assertIn('用户', stop)
        self.assertIn(best, hist)
        cfg = tr.train(self.data, options(), self.runs, noop, noop, noop)
        self.assertEqual(len(cfg['history']), 12)
        self.assertFalse(cfg['passed'])
        for kind in tr.NAMES:
            attempts = [h for h in cfg['history'] if h['algorithm'] == kind]
            self.assertTrue(all('validation' in h for h in attempts))
            self.assertEqual(len({str(h['parameters']) for h in attempts}), 3)
        for group, ix in zip(tr.PARTS, parts):
            self.assertEqual(cfg['split'][group], [self.data.rows[i][0] for i in ix])
        altered = self.data.y.copy()
        altered[parts[2]] += 10
        self.data.y = altered
        again = tr.search(self.data, tr.split(altered), options(), noop, noop, noop)[2]
        self.assertEqual(cfg['history'], again)

    def test_trial_and_integrity(self):
        small = prepare(sorted((self.root/'实验').iterdir())[:2], 'raw', noop, noop)
        cfg = tr.train(small, options(algorithm='ridge'), self.runs, noop, noop, noop)
        self.assertFalse(cfg['passed'])
        self.assertEqual(cfg['scores']['测试集']['n'], 0)
        cfg, data = weights.load(self.runs, cfg['run'])
        small.x[0] *= 1000
        small.model_id = cfg['run']
        with self.assertRaisesRegex(ValueError, '未达标'):
            weights.estimate(small, cfg, data, False)
        rows = weights.estimate(small, cfg, data, True)
        self.assertIn('超出训练范围', rows[0][-1])
        self.assertEqual(rows[0][1], weights.predict('ridge', data, small.x)[0, 0])
        (self.runs / cfg['run'] / 'model' / 'weights.npz').write_bytes(b'changed')
        with self.assertRaisesRegex(ValueError, '校验'):
            weights.load(self.runs, cfg['run'])

    def test_cancelled_publication(self):
        def cancel(*args):
            raise worker.Cancelled()
        with patch('report.publish', cancel), self.assertRaises(worker.Cancelled):
            tr.train(self.data, options(algorithm='pls'), self.runs, noop, noop, noop)
        self.assertFalse(list(self.runs.iterdir()))


class Protocol(unittest.TestCase):
    def test_cancel_and_missing_environment(self):
        with TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d/'request.tsv').write_text('spectra-v1\thistory\n', encoding='utf8')
            (d/'cancel').touch()
            worker.Job(d).run()
            self.assertIn('cancelled', (d/'result.tsv').read_text(encoding='utf8'))
            (d/'cancel').unlink()
            subprocess.run([sys.executable, '-I', '-S', '-B', '-X', 'utf8', worker.__file__, tmp],
                           check=True, timeout=15)
            self.assertIn('依赖缺失', (d/'result.tsv').read_text(encoding='utf8'))

    def test_two_distinct_manual_replies(self):
        with TemporaryDirectory() as tmp:
            d = Path(tmp)
            job = worker.Job(d)
            def respond():
                for result in ['yes', 'no']:
                    end = time.monotonic()+4
                    while not (d/'question').exists():
                        if time.monotonic() > end:
                            (d/'cancel').touch()
                            return
                        time.sleep(.02)
                    (d/'question').unlink()
                    (d/'answer.tmp').write_text(result, encoding='utf8')
                    (d/'answer.tmp').replace(d/'answer')
            thread = threading.Thread(target=respond)
            thread.start()
            self.assertTrue(job.ask(1, '1'))
            self.assertFalse(job.ask(2, '2'))
            thread.join(5)
            self.assertFalse(thread.is_alive())


if __name__ == '__main__':
    unittest.main()
