#!/usr/bin/env python3
"""Plot modeled metadata and survivor-result traffic by selectivity."""

import csv
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parents[1] / "packed_metadata_23b"
OUT_PATH = ROOT / "nif_metadata_by_selectivity.png"
REGULAR = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
BOLD = "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc"
SELECTIVITIES = (0.5, 1, 5, 10, 20)
RAW_VECTOR_BYTES = 104  # SpaceV vector + ID, as in packed_metadata_traffic.py


def font(size, bold=False):
    return ImageFont.truetype(BOLD if bold else REGULAR, size)


def main():
    with (ROOT / "traffic.csv").open(newline="") as source:
        traffic = {float(row["selectivity_percent"]): row
                   for row in csv.DictReader(source) if row["dataset"] == "spacev"}
    with (ROOT / "index_summary.csv").open(newline="") as source:
        summary = next(row for row in csv.DictReader(source)
                       if row["dataset"] == "spacev")
    baseline = int(summary["vector_references"]) * RAW_VECTOR_BYTES
    metadata = int(summary["metadata_bytes"])
    metadata_fraction = metadata / baseline

    scale = 2
    width, height = 1600, 960
    image = Image.new("RGB", (width * scale, height * scale), "white")
    draw = ImageDraw.Draw(image)

    def rect(box, color, radius=0):
        coords = tuple(round(value * scale) for value in box)
        if radius:
            draw.rounded_rectangle(coords, radius * scale, fill=color)
        else:
            draw.rectangle(coords, fill=color)

    def line(points, color, stroke=1):
        draw.line([(round(x * scale), round(y * scale)) for x, y in points],
                  fill=color, width=stroke * scale)

    def text(x, y, value, size=21, color="#172033", bold=False, anchor="la"):
        draw.text((round(x * scale), round(y * scale)), value,
                  font=font(size * scale, bold), fill=color, anchor=anchor)

    text(82, 58, "선택도별 전송량: 태그 메타데이터가 절감 효과를 제한", 36, bold=True)
    text(82, 113, "SpaceV 10M · 기존 전체 벡터 전송량 6.27 GB = 1×", 23, "#5C6877")

    rect((82, 172, 1518, 246), "#F2F5F9", 14)
    rect((112, 198, 140, 220), "#E78252", 4)
    text(152, 197, "태그 메타데이터", 20, "#394558", True)
    rect((453, 198, 481, 220), "#5F98C7", 4)
    text(493, 197, "생존 벡터 결과", 20, "#394558", True)
    line([(824, 210), (870, 210)], "#2A8D5D", 4)
    text(883, 197, "5배 대역폭 격차 기준", 20, "#394558", True)
    line([(1228, 210), (1274, 210)], "#526EAF", 4)
    text(1287, 197, "7.5배 가정", 20, "#394558", True)

    left, right = 265, 1400
    top, bottom = 315, 720
    maximum = 0.36
    y = lambda value: bottom - (bottom - top) * value / maximum

    for tick in (0, 0.1, 0.2, 0.3):
        yp = y(tick)
        line([(left, yp), (right, yp)], "#E5EAF0", 2)
        text(left - 17, yp, f"{tick:.1f}×", 18, "#69788B", anchor="rm")
    for value, color in ((0.2, "#2A8D5D"), (1 / 7.5, "#526EAF")):
        yp = y(value)
        line([(left, yp), (right, yp)], color, 3)

    positions = (370, 582, 794, 1006, 1218)
    bar_width = 108
    for selectivity, center in zip(SELECTIVITIES, positions):
        vector_fraction = float(traffic[selectivity]["expected_vector_result_bytes"]) / baseline
        total_fraction = metadata_fraction + vector_fraction
        rect((center - bar_width / 2, y(metadata_fraction),
              center + bar_width / 2, bottom), "#E78252", 5)
        rect((center - bar_width / 2, y(total_fraction),
              center + bar_width / 2, y(metadata_fraction)), "#5F98C7")
        text(center, y(total_fraction) - 34, f"{1 / total_fraction:.2f}× 절감",
             20, "#C45D2F", True, "ma")
        text(center, bottom + 22, f"{selectivity:g}%", 23, "#263447", True, "ma")
        text(center, bottom + 59, f"총 {total_fraction:.3f}×", 17,
             "#5C6877", anchor="ma")

    text(left, 835, f"고정 메타데이터 {metadata_fraction:.3f}× (1.55 GB)"
         "  +  선택도별 생존 벡터 결과 0.001–0.033×", 21, "#344054", True)
    text(left, 869, "모든 선택도에서 총 전송량이 0.20× 기준을 초과", 22,
         "#BA542C", True)
    text(82, 928, "추정치: 전체 posting 메타데이터 1회 전송. 7.5배는 별도 NiF 가정이며, CSV에는 선택도별 NiF 실측 전송량이 없음.",
         16, "#677488")

    image.save(OUT_PATH, optimize=True)
    print(OUT_PATH)


if __name__ == "__main__":
    main()
