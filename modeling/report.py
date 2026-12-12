"""Self-contained audit trail and plots for the selected estimator."""
import csv
import json
import time

from training import NAMES, PARTS, describe


def write_csv(path, headers, rows):
    with path.open('w', newline='', encoding='utf-8-sig') as stream:
        out = csv.writer(stream)
        out.writerow(headers)
        out.writerows(rows)


def _plot(path, parts, y, output, check):
    from matplotlib.figure import Figure
    colors = ('#446580', '#c38125', '#138071')
    path.mkdir()
    for histogram, file in enumerate(('actual_vs_predicted', 'errors')):
        fig = Figure(figsize=(10, 4.6), layout='constrained')
        for j, ax in enumerate(fig.subplots(1, 2)):
            for indices, label, color in zip(parts, ('Train', 'Validation', 'Test'), colors):
                if not len(indices):
                    continue
                a, p = y[indices, j], output[indices, j]
                if histogram:
                    ax.hist(p-a, bins='auto', color=color, alpha=.58, label=label)
                else:
                    ax.scatter(a, p, color=color, label=label, alpha=.8)
            if histogram:
                ax.axvline(0., linestyle='--', color='grey')
                ax.set(xlabel='Predicted - actual (percentage points)', ylabel='Bottle count')
            else:
                line = [y[:, j].min(), y[:, j].max()]
                ax.plot(line, line, linestyle='--', color='gray')
                ax.set(xlabel='Actual (wt%)', ylabel='Predicted (wt%)')
            ax.set_title('Component ' + 'AB'[j])
            ax.legend()
            ax.grid(alpha=.15)
        check()
        fig.savefig(path / (file + '.png'), dpi=150)
        fig.clear()


def publish(path, batch, parts, output, cfg, start, check):
    from openpyxl import Workbook
    from openpyxl.styles import Font, PatternFill
    from openpyxl.utils import get_column_letter
    book = Workbook()
    book.remove(book.active)

    def table(name, headers, rows, widths):
        sheet = book.create_sheet(name)
        sheet.freeze_panes = 'A2'
        sheet.append(headers)
        for cell, width in zip(sheet[1], widths, strict=True):
            cell.fill = PatternFill('solid', fgColor='365873')
            cell.font = Font(color='FFFFFF', bold=True)
            sheet.column_dimensions[get_column_letter(cell.column)].width = width
        for row in rows:
            sheet.append(row)
        sheet.auto_filter.ref = sheet.dimensions

    def values(score):
        return ['无法评估' if m is None else m for m in [*score['mae'], *score['r2']]]

    metrics = ['A MAE (百分点)', 'B MAE (百分点)', 'A R²', 'B R²']
    summary = [[name, s['n'], *values(s)] for name, s in cfg['scores'].items()]
    table('评估', ['数据集', '独立瓶数', *metrics], summary, [20]*6)
    details = [['模型编号', cfg['run']], ['来源', '模拟' if batch.spec['device'][2] == 'demo' else '真机'],
               ['状态', '达标' if cfg['passed'] else '未达标 · 仅供试验'],
               ['原因', '；'.join(cfg['reasons']) or '验证集和测试集均符合所选条件'],
               ['算法', NAMES[cfg['algorithm']]], ['最佳轮次', cfg['best_round']],
               ['训练设置', json.dumps(cfg['settings'], ensure_ascii=False)], ['停止原因', cfg['stop']],
               ['处理', '原始' if batch.spec['mode'] == 'raw' else '校正'], ['随机种子', cfg['seed']],
               ['说明', '验证集用于选择模型，测试集仅作最终评价；样品少时请谨慎解读。'],
               *[['导入提示', n] for n in batch.notes]]
    table('模型信息', ['项目', '内容'], details, [23, 108])
    trials = [[h['round'], NAMES[h['algorithm']], str(h['parameters']),
               *values(h['validation']), '；'.join(h['reasons']) or '达标', '；'.join(h['warnings'])]
              if 'validation' in h else [h['round'], NAMES[h['algorithm']], str(h['parameters']),
                                        *(['—']*4), h['error'], ''] for h in cfg['history']]
    table('逐轮验证', ['轮次', '算法', '参数', *metrics, '验证判定', '备注'], trials, [9, 22, 26, *([19]*4), 52, 50])
    headers = ['样品编号', '数据集', '真实 A (wt%)', '真实 B (wt%)', '预测 A (wt%)', '预测 B (wt%)',
               'A 误差 (预测−真实)', 'B 误差 (预测−真实)', 'A 绝对误差', 'B 绝对误差']
    rows = []
    for name, indices in zip(PARTS, parts):
        for i in indices:
            error = output[i] - batch.y[i]
            rows.append([batch.rows[i][0], name, *batch.y[i], *output[i], *error, *abs(error)])
    table('逐瓶结果', headers, rows, [18, 16, *([22]*8)])
    table('输入文件', ['光谱文件', '有效帧', '排除帧', '曝光 (ms)'], batch.files, [95, 16, 16, 16])
    book.save(path / 'report.xlsx')
    write_csv(path / 'predictions.csv', headers, rows)
    check()
    _plot(path / 'figures', parts, batch.y, output, check)
    lines = [f'{key}：{value}' for key, value in details] + [str(row) for row in trials]
    lines += [name + '：' + describe(s) for name, s in cfg['scores'].items()]
    lines.append(f'耗时 {time.monotonic() - start:.2f} s')
    (path / 'training.log').write_text('\n'.join(lines), encoding='utf-8')
