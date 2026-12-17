#!/usr/bin/env python3
"""Build a Korean PDF explaining NiF/FANNS metadata channel accounting."""
from pathlib import Path
from reportlab.lib import colors
from reportlab.lib.enums import TA_LEFT, TA_CENTER
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle, getSampleStyleSheet
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.cidfonts import UnicodeCIDFont
from reportlab.platypus import SimpleDocTemplate, Paragraph, Spacer, Table, TableStyle, PageBreak

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'query_level_metadata_10tag'
OUT.mkdir(parents=True, exist_ok=True)
PDF = OUT / 'nif_fanns_metadata_accounting_ko.pdf'

pdfmetrics.registerFont(UnicodeCIDFont('HYSMyeongJo-Medium'))
FONT = 'HYSMyeongJo-Medium'
PAGE_W, PAGE_H = A4

M = 22.5
NIF = 7.5
S = [20, 10, 5, 1, 0.5]
D = {
    'SIFT1B': {'b': 128, 'l': 60, 'k': {0.5:1388, 1:946, 5:455, 10:353, 20:248}},
    'Deep1B': {'b': 192, 'l': 40, 'k': {0.5:2349, 1:1653, 5:655, 10:520, 20:421}},
    'SpaceV1B': {'b': 100, 'l': 40, 'k': {0.5:13782, 1:3646, 5:1302, 10:550, 20:583}},
}

styles = getSampleStyleSheet()
styles.add(ParagraphStyle('KTitle', parent=styles['Title'], fontName=FONT, fontSize=21, leading=29,
                          textColor=colors.HexColor('#102a43'), spaceAfter=4))
styles.add(ParagraphStyle('KSub', parent=styles['Normal'], fontName=FONT, fontSize=11, leading=16,
                          textColor=colors.HexColor('#486581'), spaceAfter=10))
styles.add(ParagraphStyle('KH1', parent=styles['Heading1'], fontName=FONT, fontSize=14, leading=20,
                          textColor=colors.HexColor('#0b5d8c'), spaceBefore=14, spaceAfter=6))
styles.add(ParagraphStyle('KH2', parent=styles['Heading2'], fontName=FONT, fontSize=11.2, leading=16,
                          textColor=colors.HexColor('#102a43'), spaceBefore=9, spaceAfter=4))
styles.add(ParagraphStyle('KBody', parent=styles['BodyText'], fontName=FONT, fontSize=9.3, leading=14,
                          spaceAfter=5))
styles.add(ParagraphStyle('KSmall', parent=styles['BodyText'], fontName=FONT, fontSize=8.1, leading=11,
                          textColor=colors.HexColor('#486581'), spaceAfter=4))
styles.add(ParagraphStyle('KFormula', parent=styles['BodyText'], fontName=FONT, fontSize=10, leading=16,
                          backColor=colors.HexColor('#f0f4f8'), borderColor=colors.HexColor('#cbd5e1'),
                          borderWidth=0.5, borderPadding=7, spaceBefore=5, spaceAfter=8))
styles.add(ParagraphStyle('KCallout', parent=styles['BodyText'], fontName=FONT, fontSize=10, leading=15,
                          backColor=colors.HexColor('#eef7fb'), borderColor=colors.HexColor('#177eae'),
                          borderWidth=1.2, borderPadding=9, spaceBefore=4, spaceAfter=10))


def P(text, style='KBody'):
    return Paragraph(text, styles[style])


def table(rows, widths, font_size=7.7, header=True):
    content = [[P(str(v), 'KSmall') if isinstance(v, str) else v for v in row] for row in rows]
    t = Table(content, colWidths=widths, repeatRows=1 if header else 0, hAlign='LEFT')
    ts = [
        ('GRID', (0,0), (-1,-1), 0.35, colors.HexColor('#cbd5e1')),
        ('VALIGN', (0,0), (-1,-1), 'MIDDLE'),
        ('LEFTPADDING', (0,0), (-1,-1), 4), ('RIGHTPADDING', (0,0), (-1,-1), 4),
        ('TOPPADDING', (0,0), (-1,-1), 4), ('BOTTOMPADDING', (0,0), (-1,-1), 4),
        ('FONTNAME', (0,0), (-1,-1), FONT), ('FONTSIZE', (0,0), (-1,-1), font_size),
        ('ALIGN', (1,0), (-1,-1), 'RIGHT'),
        ('BACKGROUND', (0,0), (-1,0), colors.HexColor('#1f5f85')),
        ('TEXTCOLOR', (0,0), (-1,0), colors.white),
    ]
    if len(rows) > 2:
        for index in range(2, len(rows), 2):
            ts.append(('BACKGROUND', (0,index), (-1,index), colors.HexColor('#f8fafc')))
    t.setStyle(TableStyle(ts))
    return t


def footer(canvas, doc):
    canvas.saveState()
    canvas.setStrokeColor(colors.HexColor('#cbd5e1'))
    canvas.line(doc.leftMargin, 12*mm, PAGE_W-doc.rightMargin, 12*mm)
    canvas.setFont(FONT, 7.3)
    canvas.setFillColor(colors.HexColor('#627d98'))
    canvas.drawString(doc.leftMargin, 8*mm, 'NiF–FANNS metadata channel accounting | 10 tags × 18 bit')
    canvas.drawRightString(PAGE_W-doc.rightMargin, 8*mm, f'{doc.page}')
    canvas.restoreState()

story = []
story += [
    P('NiF의 7.5× channel 절감은<br/>metadata를 포함하면 얼마가 되는가?', 'KTitle'),
    P('Controller-based FANNS가 survivor vector 하나를 결정하기 위해 전송해야 하는 tag metadata를 NiF vector traffic에 합산한 channel-accounting 모델', 'KSub'),
    P('<b>핵심 결론.</b> NiF만 보면 vector 하나는 7.5× 줄어든다. 그러나 10개의 18-bit tag를 controller로 보내면, 10% selectivity에서 survivor vector 하나에 평균 225 B의 metadata가 귀속된다. 따라서 metadata까지 합산한 vector-level 유효 감소율은 SIFT1B 0.529×, Deep1B 0.766×, SpaceV1B 0.420×이다. 세 데이터셋 모두 5×에 크게 못 미친다.', 'KCallout'),
    P('1. 계산 단위와 가정', 'KH1'),
    P('• <b>계산 단위:</b> filter를 통과해 channel로 이동하는 survivor vector 하나<br/>'
      '• <b>NiF vector traffic:</b> raw vector B가 B/7.5 B로 감소한다고 가정<br/>'
      '• <b>Metadata:</b> vector당 10 tags × 18 bit = 180 bit = <b>22.5 B</b><br/>'
      '• <b>선택도:</b> s%라면 candidate 1/s개 중 평균 한 개가 survivor<br/>'
      '• <b>INI:</b> recall 0.94 설정의 SearchInternalResultNum을 probe posting-cluster 수 K로 사용', 'KBody'),
    P('각 vector metadata record를 독립적으로 byte-align하면 22.5 B가 아닌 23 B가 된다. 이 보고서는 NiF에 가장 유리한 22.5 B를 사용한다. codeword padding, header, alignment는 제외했으므로 실제 controller traffic은 더 커질 수 있다.', 'KCallout'),
    P('2. 왜 cluster 수와 cluster당 벡터 수가 survivor 하나당 식에서 사라지는가?', 'KH1'),
    P('한 query가 K개의 cluster를 probe하고 각 cluster에 평균 L개의 vector가 있다고 하자.', 'KBody'),
    P('Candidate vectors/query = K × L<br/>Metadata/query = K × L × M<br/>Expected survivor vectors/query = K × L × s', 'KFormula'),
    P('따라서 survivor 하나에 귀속되는 metadata는 다음과 같다.', 'KBody'),
    P('Metadata per survivor = (K × L × M) / (K × L × s) = M / s', 'KFormula'),
    P('<b>K와 L은 metadata 총량과 survivor 수를 같은 비율로 확대</b>하므로, survivor 하나당 평균을 낼 때 상쇄된다. 이 상쇄는 metadata M과 selectivity s가 모든 candidate에 균일하게 적용된다는 기대값 모델에서 정확하다.', 'KBody'),
    P('<b>중요:</b> K와 L이 중요하지 않다는 뜻은 아니다. Query 전체 channel traffic은 K×L에 비례한다. 낮은 selectivity에서 INI가 더 큰 K를 요구하면 QPS와 절대 traffic은 크게 나빠진다. K와 L은 <b>query-level traffic</b>을 위해 필요하고, M/s는 <b>survivor-level burden</b>을 위한 값이다.', 'KCallout'),
]

story.append(PageBreak())
story += [P('3. INI 입력값: probe cluster 수 K', 'KH1')]
rows = [['Dataset', 'Raw vector B', 'Vectors / cluster L', '20%', '10%', '5%', '1%', '0.5%']]
for name, d in D.items():
    rows.append([name, f'{d["b"]} B', d['l'], *[f'{d["k"][s]:,}' for s in S]])
story += [table(rows, [25*mm, 23*mm, 30*mm, 16*mm, 16*mm, 16*mm, 16*mm, 16*mm]),
          P('SIFT: evaluation/sift/sift10m-0.94-*.ini; Deep: evaluation/deep/deep10m-0.94-*.ini; SpaceV: evaluation/spacev1b/spacev1b10m-0.94-*.ini.', 'KSmall'),
          P('4. NiF 7.5×에 metadata를 합친 유효 감소율', 'KH1'),
          P('NiF만 사용할 때 raw vector B는 B/7.5가 되어 7.5× 감소한다. Controller FANNS에서는 survivor 하나를 결정하기 위해 M/s B의 metadata까지 channel로 가져와야 한다.', 'KBody'),
          P('Total channel bytes per survivor = M/s + B/7.5<br/>Effective reduction vs. one raw vector = B / (M/s + B/7.5)', 'KFormula')]
rows = [['Selectivity', 'Metadata / survivor', 'SIFT1B (128 B)', 'Deep1B (192 B)', 'SpaceV1B (100 B)']]
for s in S:
    row = [f'{s:g}%', f'{M/(s/100):,.1f} B']
    for d in D.values():
        b = d['b']; total = M/(s/100) + b/NIF; r = b/total
        row.append(f'{r:.3f}×\n{total:.1f} B ({total/b:.2f}× raw)')
    rows.append(row)
story += [table(rows, [26*mm, 32*mm, 39*mm, 39*mm, 39*mm], 7.3),
          P('읽는 법: 10%에서 SIFT1B의 0.529×는 raw vector 128 B보다 metadata 포함 channel traffic이 1/0.529 = 1.89× 크다는 뜻이다. 감소가 아니라 traffic 증가 상태다.', 'KBody'),
          P('10% byte breakdown', 'KH2')]
rows = [['Dataset', 'NiF vector B/7.5', 'Metadata M/s', 'Total / survivor', 'Raw vector 대비 traffic']]
for name, d in D.items():
    b=d['b']; total=M/.1+b/NIF
    rows.append([name, f'{b/NIF:.1f} B', '225 B', f'{total:.1f} B', f'{total/b:.2f}×'])
story.append(table(rows, [31*mm, 35*mm, 32*mm, 35*mm, 45*mm]))

story.append(PageBreak())
story += [
    P('5. Cluster 수가 반영된 query 전체 traffic', 'KH1'),
    P('Query 전체 traffic에는 K와 L이 상쇄되지 않는다.', 'KBody'),
    P('Total bytes/query = K × L × (M + s × B/7.5)', 'KFormula'),
]
rows = [['Dataset', 'Selectivity', 'Clusters K', 'Candidates K×L', 'Metadata/query', 'NiF vectors/query', 'Total/query']]
for name, d in D.items():
    for s in S:
        n=d['k'][s]*d['l']; vector=n*(s/100)*d['b']/NIF; meta=n*M
        rows.append([name, f'{s:g}%', f'{d["k"][s]:,}', f'{n:,.0f}', f'{meta/1024:,.1f} KiB', f'{vector/1024:,.1f} KiB', f'{(meta+vector)/1024:,.1f} KiB'])
story += [table(rows, [22*mm, 19*mm, 23*mm, 29*mm, 32*mm, 31*mm, 31*mm], 6.9),
          Spacer(1, 4*mm),
          P('예: SpaceV1B에서 selectivity가 10%에서 0.5%로 낮아지면 K는 550에서 13,782로 증가한다. 따라서 metadata traffic은 483.4 KiB/query에서 12,113.1 KiB/query로 증가한다. 낮은 selectivity가 absolute QPS에 불리해질 수 있는 직접 원인이다.', 'KCallout'),
          P('6. 그림과 논문의 메시지', 'KH1'),
          P('• <b>문제 제기:</b> selectivity별 metadata bytes charged per survivor (112.5 B → 4,500 B)를 막대로 제시한다.<br/>'
            '• <b>NiF 대비:</b> 동일 막대 위에 NiF vector B/7.5를 쌓아 7.5×가 유지되지 않음을 보인다.<br/>'
            '• <b>시스템 영향:</b> 보조 패널에 INI K값을 반영한 total metadata/query를 제시한다.<br/>'
            '• <b>정확한 용어:</b> 첫 지표는 “survivor-level amortized channel burden”이다. raw-scan 전체 query reduction과는 다른 지표다.', 'KBody'),
          P('7. 해석의 범위', 'KH1'),
          P('이 모델은 controller가 모든 candidate의 metadata를 channel로 받아 filtering하고, vector는 survivor에 대해서만 NiF traffic을 발생시킨다고 가정한다. Flash-side metadata filtering으로 metadata가 channel을 건너지 않으면 M/s 항은 사라진다. 이것이 in-flash processing의 핵심 이점이다.', 'KBody'),
          P('실제 posting 길이의 분산, codeword/page padding, metadata header는 포함하지 않았다. 이 항목들은 controller-side traffic을 증가시키므로 본 결과는 controller 방식에 유리한 하한이다.', 'KBody'),
          Spacer(1, 4*mm),
          P('Generated from SPTAG evaluation INIs and user-supplied average cluster sizes: SIFT 60, Deep 40, SpaceV 40. Deep raw vector size: 192 B.', 'KSmall')]

doc = SimpleDocTemplate(str(PDF), pagesize=A4, leftMargin=13*mm, rightMargin=13*mm, topMargin=14*mm, bottomMargin=17*mm)
doc.build(story, onFirstPage=footer, onLaterPages=footer)
print(PDF)
