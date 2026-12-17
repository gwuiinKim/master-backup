#!/usr/bin/env python3
"""Create a Korean HTML report for query-level FANNS metadata accounting."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'query_level_metadata_10tag'
OUT.mkdir(parents=True, exist_ok=True)
HTML = OUT / 'nif_fanns_metadata_accounting_ko.html'

selectivities = [20, 10, 5, 1, 0.5]
datasets = {
    'SIFT1B': {
        'b': 128, 'l': 60,
        'k': {0.5: 1388, 1: 946, 5: 455, 10: 353, 20: 248},
        'source': 'SPTAG/Release/evaluation/sift/sift10m-0.94-{s}.ini',
    },
    'Deep1B': {
        'b': 192, 'l': 40,
        'k': {0.5: 2349, 1: 1653, 5: 655, 10: 520, 20: 421},
        'source': 'SPTAG/Release/evaluation/deep/deep10m-0.94-{s}.ini',
    },
    'SpaceV1B': {
        'b': 100, 'l': 40,
        'k': {0.5: 13782, 1: 3646, 5: 1302, 10: 550, 20: 583},
        'source': 'SPTAG/Release/evaluation/spacev1b/spacev1b10m-0.94-{s}.ini',
    },
}
m = 22.5
nif_reduction = 7.5

def pct(s):
    return f'{s:g}%'

def kbytes(value):
    return f'{value / 1024:,.1f} KiB'

def effective(b, s):
    return b / (m / (s / 100) + b / nif_reduction)

def traffic_ratio(b, s):
    return 1 / effective(b, s)

input_rows = []
for name, d in datasets.items():
    cells = ''.join(f'<td>{d["k"][s]:,}</td>' for s in selectivities)
    input_rows.append(f'<tr><td>{name}</td><td>{d["b"]} B</td><td>{d["l"]}</td>{cells}</tr>')

survivor_rows = []
for s in selectivities:
    cells = [f'<td>{pct(s)}</td>', f'<td>{m / (s / 100):,.1f} B</td>']
    for _, d in datasets.items():
        b = d['b']
        total = m / (s / 100) + b / nif_reduction
        r = b / total
        cells.append(f'<td><b>{r:.3f}×</b><br><span class="muted">{total:,.1f} B ({total / b:.2f}× raw)</span></td>')
    survivor_rows.append('<tr>' + ''.join(cells) + '</tr>')

query_rows = []
for name, d in datasets.items():
    for s in selectivities:
        n = d['k'][s] * d['l']
        vector = n * (s / 100) * d['b'] / nif_reduction
        metadata = n * m
        total = metadata + vector
        query_rows.append(
            f'<tr><td>{name}</td><td>{pct(s)}</td><td>{d["k"][s]:,}</td><td>{n:,.0f}</td>'
            f'<td>{kbytes(metadata)}</td><td>{kbytes(vector)}</td><td><b>{kbytes(total)}</b></td></tr>'
        )

html = f'''<!doctype html>
<html lang="ko">
<head>
<meta charset="utf-8">
<title>NiF–FANNS metadata channel accounting</title>
<style>
@page {{ size: A4; margin: 15mm 13mm 16mm; }}
body {{ font-family: "Noto Sans CJK KR", "Noto Sans KR", sans-serif; color:#18212f; font-size:10pt; line-height:1.45; }}
h1 {{ font-size:22pt; letter-spacing:-0.5pt; margin:0 0 4px; color:#102a43; }}
h2 {{ font-size:14pt; color:#0b5d8c; border-bottom:1.3px solid #a5c8da; padding-bottom:4px; margin:20px 0 8px; }}
h3 {{ font-size:11pt; margin:14px 0 4px; color:#102a43; }}
p {{ margin:5px 0; }}
.lead {{ font-size:12pt; color:#334e68; }}
.box {{ background:#eef7fb; border-left:4px solid #177eae; padding:10px 13px; margin:10px 0; }}
.warn {{ background:#fff7e8; border-left-color:#d9822b; }}
.eq {{ background:#f5f7fa; border:1px solid #d9e2ec; padding:9px 12px; margin:8px 0; font-family:"DejaVu Sans", sans-serif; }}
table {{ border-collapse:collapse; width:100%; margin:7px 0 12px; font-size:8.4pt; }}
th {{ background:#1f5f85; color:white; font-weight:700; }}
th, td {{ border:1px solid #cbd5e1; padding:5px 6px; text-align:right; vertical-align:middle; }}
th:first-child, td:first-child {{ text-align:left; }}
tr:nth-child(even) td {{ background:#f8fafc; }}
.muted {{ color:#627d98; font-size:7.7pt; }}
.good {{ color:#0f766e; font-weight:700; }}
bad {{ color:#b42318; font-weight:700; }}
ul {{ margin:4px 0 4px 20px; padding:0; }}
li {{ margin:3px 0; }}
.footer {{ margin-top:16px; padding-top:7px; border-top:1px solid #cbd5e1; color:#627d98; font-size:8pt; }}
</style>
</head>
<body>
<h1>NiF의 7.5× channel 절감은 metadata를 포함하면 얼마가 되는가?</h1>
<p class="lead">Controller-based FANNS가 survivor vector 하나를 결정하기 위해 전송해야 하는 tag metadata를 NiF vector traffic에 합산한 channel-accounting 모델</p>

<div class="box">
<b>핵심 결론.</b> NiF만 보면 vector 하나는 7.5× 줄어든다. 그러나 10개의 18-bit tag를 controller로 보내면, 10% selectivity에서 survivor vector 하나에 평균 225 B의 metadata가 귀속된다. 따라서 metadata까지 합산한 vector-level 유효 감소율은 SIFT1B 0.529×, Deep1B 0.766×, SpaceV1B 0.420×이다. 세 데이터셋 모두 5×에 크게 못 미친다.
</div>

<h2>1. 계산 단위와 가정</h2>
<ul>
<li><b>계산 단위:</b> filter를 통과해 channel로 이동하는 survivor vector 하나.</li>
<li><b>NiF vector traffic:</b> raw vector B가 B/7.5 B로 감소한다고 가정.</li>
<li><b>Metadata:</b> vector당 10 tags × 18 bit = 180 bit = <b>22.5 B</b>. 여러 vector의 bit field를 이어 붙이는 이상적 bit-packing이다.</li>
<li><b>선택도:</b> s%라면 candidate 1/s개 중 평균 한 개가 survivor다.</li>
<li><b>INI:</b> recall 0.94 설정의 <code>SearchInternalResultNum</code>을 probe posting-cluster 수 K로 사용했다.</li>
</ul>
<div class="warn box">
각 vector metadata record를 독립적으로 byte-align하면 22.5 B가 아닌 23 B가 된다. 이 보고서는 NiF에 가장 유리한 22.5 B를 사용한다. codeword padding, header, alignment는 제외했으므로 실제 controller traffic은 이 값보다 커질 수 있다.
</div>

<h2>2. 왜 cluster 수와 cluster당 벡터 수가 survivor 하나당 식에서 사라지는가?</h2>
<p>한 query가 K개의 cluster를 probe하고 각 cluster에 평균 L개의 vector가 있다고 하자.</p>
<div class="eq">
Candidate vectors per query = K × L<br>
Metadata per query = K × L × M<br>
Expected survivor vectors per query = K × L × s
</div>
<p>따라서 survivor 하나에 귀속되는 metadata는:</p>
<div class="eq">
Metadata per survivor = (K × L × M) / (K × L × s) = M / s
</div>
<p><b>K와 L은 metadata 총량과 survivor 수를 같은 비율로 확대</b>하므로, survivor 하나당 평균을 낼 때 상쇄된다. 이는 metadata 크기 M과 selectivity s가 모든 candidate에 균일하게 적용된다는 기대값 모델에서만 정확하다.</p>
<div class="warn box">
이 상쇄가 “cluster 수가 중요하지 않다”는 뜻은 아니다. Query 전체 channel traffic은 K×L에 비례한다. 낮은 selectivity에서 INI가 더 큰 K를 요구하면 QPS와 절대 traffic은 크게 나빠진다. K와 L은 <b>query-level traffic</b>을 위해 반드시 필요하고, M/s는 <b>survivor-level burden</b>을 위한 값이다.
</div>

<h2>3. INI 입력값: probe cluster 수 K</h2>
<table><tr><th>Dataset</th><th>Raw vector B</th><th>Vectors / cluster L</th><th>20%</th><th>10%</th><th>5%</th><th>1%</th><th>0.5%</th></tr>{''.join(input_rows)}</table>
<p class="muted">SIFT: evaluation/sift/sift10m-0.94-*.ini; Deep: evaluation/deep/deep10m-0.94-*.ini; SpaceV: evaluation/spacev1b/spacev1b10m-0.94-*.ini.</p>

<h2>4. NiF 7.5×에 metadata를 합친 유효 감소율</h2>
<div class="eq">
Total channel bytes per survivor = M/s + B/7.5<br>
Effective reduction vs. one raw vector = B / (M/s + B/7.5)
</div>
<table><tr><th>Selectivity</th><th>Metadata / survivor</th><th>SIFT1B (128 B)</th><th>Deep1B (192 B)</th><th>SpaceV1B (100 B)</th></tr>{''.join(survivor_rows)}</table>
<p><b>읽는 법:</b> 10%에서 SIFT1B의 0.529×는 raw vector 128 B보다 metadata 포함 channel traffic이 1/0.529 = 1.89× 크다는 뜻이다. “감소율”이 아니라 traffic이 증가한 상태다.</p>

<h3>10% 예시</h3>
<table><tr><th>Dataset</th><th>NiF vector B/7.5</th><th>Metadata M/s</th><th>Total / survivor</th><th>Raw vector 대비 traffic</th></tr>
<tr><td>SIFT1B</td><td>17.1 B</td><td>225 B</td><td>242.1 B</td><td><bad>1.89×</bad></td></tr>
<tr><td>Deep1B</td><td>25.6 B</td><td>225 B</td><td>250.6 B</td><td><bad>1.31×</bad></td></tr>
<tr><td>SpaceV1B</td><td>13.3 B</td><td>225 B</td><td>238.3 B</td><td><bad>2.38×</bad></td></tr>
</table>

<h2>5. Cluster 수가 반영된 query 전체 traffic</h2>
<p>Controller FANNS channel traffic은 다음이다.</p>
<div class="eq">Total bytes / query = K × L × (M + s × B/7.5)</div>
<table><tr><th>Dataset</th><th>Selectivity</th><th>Clusters K</th><th>Candidates K×L</th><th>Metadata / query</th><th>NiF vectors / query</th><th>Total / query</th></tr>{''.join(query_rows)}</table>
<p>예를 들어 SpaceV1B에서 selectivity가 10%에서 0.5%로 낮아지면 K는 550에서 13,782로 증가한다. 따라서 metadata traffic은 483.4 KiB/query에서 12,113.1 KiB/query로 증가한다. 낮은 selectivity가 QPS에 불리해질 수 있는 직접 원인이다.</p>

<h2>6. 이 수치를 논문 그림에 쓰는 방법</h2>
<ul>
<li><b>문제 제기 그림:</b> selectivity별 <i>Metadata bytes charged per survivor vector</i> (112.5 B → 4,500 B)를 막대로 그리고, NiF vector B/7.5를 작은 색상 구간으로 쌓는다.</li>
<li><b>핵심 선:</b> raw vector 크기 B와 channel bandwidth target 5×를 기준선으로 표시한다. 10%에서 이미 metadata 포함 traffic이 raw vector보다 크다는 점을 강조한다.</li>
<li><b>시스템 영향 그림:</b> INI K값을 반영한 total metadata/query를 보조 패널에 둔다. SpaceV1B의 낮은 selectivity에서 metadata traffic이 폭증하는 점을 보여준다.</li>
<li><b>용어:</b> 첫 번째 지표는 “survivor-level amortized channel burden”으로 표기한다. 이는 raw-scan 전체 query reduction과 다른 지표다.</li>
</ul>

<h2>7. 해석의 범위</h2>
<ul>
<li>이 모델은 controller가 모든 candidate의 metadata를 channel로 받아 filtering하고, vector는 survivor에 대해서만 NiF traffic을 발생시킨다고 가정한다.</li>
<li>flash-side metadata filtering으로 metadata가 channel을 건너지 않으면 M/s 항은 사라진다. 이것이 in-flash processing의 핵심 이점이다.</li>
<li>실제 posting 길이의 분산, codeword/page padding, metadata header는 포함하지 않았다. 이 항목들은 controller-side traffic을 증가시키므로 여기의 결과는 낙관적 하한이다.</li>
</ul>

<p class="footer">Generated from SPTAG evaluation INIs and user-supplied average cluster sizes (SIFT 60, Deep 40, SpaceV 40). Calculation script: analysis/scripts/calculate_query_level_metadata.py</p>
</body></html>'''
HTML.write_text(html, encoding='utf-8')
print(HTML)
