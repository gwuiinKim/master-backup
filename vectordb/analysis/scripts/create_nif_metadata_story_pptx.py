#!/usr/bin/env /usr/bin/python3
"""Create two editable presentation slides about NiF metadata traffic."""

import csv
import socket
import subprocess
import tempfile
import time
from pathlib import Path

import uno
from com.sun.star.beans import PropertyValue
from com.sun.star.awt import Point, Size


ROOT = Path(__file__).resolve().parents[1] / "packed_metadata_23b"
OUTPUT = ROOT / "nif_fanns_core_question_editable.pptx"
NAVY = 0x172033
MUTED = 0x607085
GRID = 0xE4EAF0
BLUE = 0x5E97C6
ORANGE = 0xE47E4D
GREEN = 0x23835B
LIGHT = 0xF3F6FA
SELECTIVITIES = (0.5, 1, 5, 10, 20)
RAW_VECTOR_BYTES = 104.0
TAG_CODEWORD_BYTES = 100.0
TAG_PAYLOAD_BYTES = 10 * 18 / 8


def prop(name, value):
    result = PropertyValue()
    result.Name = name
    result.Value = value
    return result


class Slide:
    def __init__(self, document, page):
        self.document = document
        self.page = page
        page.Width, page.Height = 28000, 15750

    def shape(self, service, x, y, w, h):
        obj = self.document.createInstance(f"com.sun.star.drawing.{service}")
        obj.Position = Point(round(x), round(y))
        obj.Size = Size(max(1, round(w)), max(1, round(h)))
        self.page.add(obj)
        return obj

    def text(self, value, x, y, w, h, size=16, color=NAVY, bold=False, align=None):
        obj = self.shape("TextShape", x, y, w, h)
        obj.String = value
        obj.CharFontName = "Noto Sans CJK KR"
        obj.CharHeight = float(size)
        obj.CharColor = color
        obj.CharWeight = 150.0 if bold else 100.0
        obj.FillStyle = 0
        obj.LineStyle = 0
        if align is not None:
            obj.ParaAdjust = align
        return obj

    def rect(self, x, y, w, h, color):
        obj = self.shape("RectangleShape", x, y, w, h)
        obj.FillStyle = 1
        obj.FillColor = color
        obj.LineStyle = 0
        return obj

    def line(self, x1, y1, x2, y2, color, thickness=20):
        obj = self.shape("LineShape", x1, y1, x2 - x1, y2 - y1)
        obj.LineColor = color
        obj.LineWidth = thickness
        return obj

    def heading(self, title, subtitle, number):
        self.rect(0, 0, 28000, 180, NAVY)
        self.text(title, 1200, 550, 25500, 1150, 24, NAVY, True)
        self.text(subtitle, 1200, 1760, 25500, 700, 13, MUTED)
        self.text(f"{number:02d} / 02", 25000, 14800, 1900, 350,
                  11, MUTED, align=2)


def first_slide(slide, summary):
    vector_fraction = 1 / 7.5
    metadata_fraction = TAG_PAYLOAD_BYTES / RAW_VECTOR_BYTES
    total = vector_fraction + metadata_fraction
    metadata_target = 0.2 - vector_fraction

    slide.heading("필터 태그가 NiF의 채널 이점을 잠식하는가?",
                  "핵심 질문: 메타데이터 전송을 줄여 NiF의 이점을 유지할 수 있는가?", 1)

    slide.rect(1200, 2560, 25500, 1000, LIGHT)
    slide.text("정규화 기준: 기존 전체 벡터 전송 1×", 1500, 2790, 10000, 540,
               15, NAVY, True)
    slide.text("플래시 : 채널 대역폭 격차 = 5×  →  필요 감소율 ≥ 5×", 13200, 2790, 13200, 540,
               15, NAVY, True)

    chart_top, chart_bottom = 4700, 10900
    y = lambda fraction: chart_bottom - (chart_bottom - chart_top) * fraction / 1.15
    target_y = y(0.2)
    slide.rect(2200, target_y, 23300, chart_bottom - target_y, 0xEEF8F2)
    slide.line(2200, target_y, 25500, target_y, GREEN, 38)

    centers = (6100, 14000, 21900)
    width = 2600
    slide.text("① NiF", 4250, 3950, 3700, 620, 20, BLUE, True, 3)
    slide.text("② FANNS", 11900, 3950, 4200, 620, 20, ORANGE, True, 3)
    slide.text("③ 연구 목표", 19700, 3950, 4500, 620, 20, GREEN, True, 3)
    slide.text("→", 9600, 6450, 1200, 750, 28, MUTED, True, 3)
    slide.text("→", 17500, 6450, 1200, 750, 28, MUTED, True, 3)

    vector_height = chart_bottom - y(vector_fraction)
    metadata_height = y(vector_fraction) - y(total)
    goal_metadata_height = y(vector_fraction) - y(0.2)

    slide.rect(centers[0] - width / 2, y(vector_fraction), width, vector_height, BLUE)
    slide.text(f"{vector_fraction:.3f}×", centers[0] - 1900,
               y(vector_fraction) - 780, 3800, 620, 21, BLUE, True, 3)

    slide.rect(centers[1] - width / 2, y(vector_fraction), width, vector_height, BLUE)
    slide.rect(centers[1] - width / 2, y(total), width, metadata_height, ORANGE)
    slide.text(f"{total:.3f}×", centers[1] - 1900,
               y(total) - 750, 3800, 620, 21, ORANGE, True, 3)

    slide.rect(centers[2] - width / 2, y(vector_fraction), width, vector_height, BLUE)
    slide.rect(centers[2] - width / 2, target_y, width, goal_metadata_height, 0xA3D8B8)
    slide.text("5× 이상", centers[2] - 2200,
               target_y - 1060, 4400, 600, 17, GREEN, True, 3)

    slide.text("벡터 7.5배 감소", 3800, 11300, 4600, 560,
               16, BLUE, True, 3)
    slide.text("태그 전송 추가", 11700, 11300, 4600, 560,
               16, ORANGE, True, 3)
    slide.text("태그 전송 절감", 19600, 11300, 4600, 560,
               16, GREEN, True, 3)
    slide.text("채널 여유 확보", 3800, 11870, 4600, 540,
               14, MUTED, False, 3)
    slide.text("10 tags × 18 bit", 11350, 11870, 5300, 540,
               14, MUTED, False, 3)
    slide.text("전체 감소율 5× 이상", 19250, 11870, 5300, 540,
               14, MUTED, False, 3)

    slide.rect(1200, 12800, 25500, 1100, 0xFFF1EA)
    slide.text("핵심 질문: 태그 전송을 줄여 NiF의 전체 감소율을 다시 5× 이상으로 높일 수 있는가?",
               1650, 13090, 24000, 650, 18, ORANGE, True)
    slide.text("모형: SpaceV 원본 벡터 + ID = 104 B, 태그 10개 × 18 bit = 22.5 B를 이상적으로 bit-pack, NiF 벡터 7.5배 감소 가정."
               " 오른쪽 막대는 실측 성능이 아닌 목표치.",
               1200, 14450, 25000, 450, 11, MUTED)


def second_slide(slide, summary, rows):
    metadata_per_candidate = TAG_PAYLOAD_BYTES
    raw_vector_bytes = RAW_VECTOR_BYTES
    reduction = 7.5
    selectivities = SELECTIVITIES

    slide.heading("태그를 이상적으로 압축해도, 모든 선택도에서 5배에 못 미침",
                  "FANNS에 유리한 가정: 태그는 모든 후보, NiF 벡터는 생존 후보에만 전송", 2)
    slide.rect(1200, 2440, 7500, 1410, LIGHT)
    slide.rect(9250, 2440, 7500, 1410, LIGHT)
    slide.rect(17300, 2440, 9500, 1410, LIGHT)
    slide.text("원본 벡터", 1550, 2660, 5000, 420, 14, NAVY, True)
    slide.text("B = 104 B", 1550, 3100, 5400, 560, 21, NAVY, True)
    slide.text("필터 태그", 9600, 2660, 6000, 420, 14, ORANGE, True)
    slide.text("M = 22.5 B", 9600, 3100, 5600, 560, 21, ORANGE, True)
    slide.text("유효 절감", 17650, 2660, 4500, 420, 14, GREEN, True)
    slide.text("R(s) = B / [ M + sB / 7.5 ]", 17650, 3100, 8400, 560,
               16, GREEN, True)

    chart_left, chart_right = 3700, 25300
    chart_top, chart_bottom = 4950, 11800
    y = lambda value: chart_bottom - (chart_bottom - chart_top) * (value - 3.4) / 1.8
    for tick in (3.5, 4.0, 4.5, 5.0):
        slide.line(chart_left, y(tick), chart_right, y(tick), GRID, 18)
    target_y = y(5.0)
    slide.line(chart_left, target_y, chart_right, target_y, GREEN, 45)
    slide.text("5× 기준", chart_right - 4500, target_y - 640,
               4100, 500, 16, GREEN, True, 2)
    slide.text("선택도별 유효 전송량 감소율", chart_left, 4230, 7600, 480, 15, NAVY, True)

    centers = (5850, 10000, 14150, 18300, 22450)
    bar_width = 1650
    for selectivity, center in zip(selectivities, centers):
        s = selectivity / 100
        effective_reduction = raw_vector_bytes / (metadata_per_candidate + s * raw_vector_bytes / reduction)
        top = y(effective_reduction)
        slide.rect(center - bar_width / 2, top, bar_width, chart_bottom - top, ORANGE)
        slide.text(f"{effective_reduction:.2f}×", center - 1450, top - 680,
                   2900, 580, 20, ORANGE, True, 3)
        slide.text(f"{selectivity:g}%", center - 1100, chart_bottom + 290,
                   2200, 520, 16, NAVY, True, 3)

    slide.rect(1200, 13400, 25500, 900, 0xFFF1EA)
    slide.text("태그만 원본 벡터의 21.6% → 잔여 벡터 전송까지 더하면 5배에 못 미침",
               1550, 13650, 24500, 520, 16, ORANGE, True)
    slide.text("이는 FANNS에 가장 유리한 하한선이다. codeword 정렬·패딩·전송 헤더는 포함하지 않았으며, 포함하면 감소율은 더 낮아진다.",
               1200, 14600, 25000, 450, 11, MUTED)


def main():
    with (ROOT / "index_summary.csv").open(newline="") as source:
        summary = next(row for row in csv.DictReader(source)
                       if row["dataset"] == "spacev")
    with (ROOT / "traffic.csv").open(newline="") as source:
        rows = {float(row["selectivity_percent"]): row
                for row in csv.DictReader(source) if row["dataset"] == "spacev"}

    with tempfile.TemporaryDirectory(prefix="nif-slide-") as profile:
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        process = subprocess.Popen([
            "libreoffice", "--headless", "--norestore", "--nodefault",
            "--nofirststartwizard", f"-env:UserInstallation=file://{profile}",
            f"--accept=socket,host=127.0.0.1,port={port};urp;StarOffice.ServiceManager",
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            context = uno.getComponentContext()
            resolver = context.ServiceManager.createInstanceWithContext(
                "com.sun.star.bridge.UnoUrlResolver", context)
            office = None
            for _ in range(80):
                try:
                    office = resolver.resolve(
                        f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
                    break
                except Exception:
                    time.sleep(0.1)
            if office is None:
                raise RuntimeError("LibreOffice UNO did not start")
            desktop = office.ServiceManager.createInstanceWithContext(
                "com.sun.star.frame.Desktop", office)
            document = desktop.loadComponentFromURL(
                "private:factory/simpress", "_blank", 0,
                (prop("Hidden", True),))
            first = document.DrawPages.getByIndex(0)
            while first.Count:
                first.remove(first.getByIndex(0))
            first_slide(Slide(document, first), summary)
            second = document.DrawPages.insertNewByIndex(1)
            second_slide(Slide(document, second), summary, rows)
            document.storeAsURL(uno.systemPathToFileUrl(str(OUTPUT)), (
                prop("FilterName", "Impress MS PowerPoint 2007 XML"),
                prop("Overwrite", True),
            ))
            document.close(True)
            desktop.terminate()
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=10)
    print(OUTPUT)


if __name__ == "__main__":
    main()
