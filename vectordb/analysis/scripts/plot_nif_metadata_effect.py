#!/usr/bin/env python3
"""Draw a normalized traffic budget for NiF with packed metadata."""

import csv
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parents[1] / "packed_metadata_23b"
OUT_PATH = ROOT / "nif_metadata_effect.png"
FONT_REGULAR = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
FONT_BOLD = "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc"
VECTOR_BYTES_PER_REFERENCE = 104  # SpaceV: 100-byte vector + 4-byte ID
NIF_REDUCTION = 7.5
FLASH_TO_CHANNEL_BANDWIDTH = 5.0


def font(size, bold=False):
    return ImageFont.truetype(FONT_BOLD if bold else FONT_REGULAR, size)


def main():
    with (ROOT / "index_summary.csv").open(newline="") as source:
        summary = next(row for row in csv.DictReader(source)
                       if row["dataset"] == "spacev")

    baseline_bytes = int(summary["vector_references"]) * VECTOR_BYTES_PER_REFERENCE
    nif_vector_bytes = baseline_bytes / NIF_REDUCTION
    metadata_bytes = int(summary["metadata_bytes"])
    total_bytes = nif_vector_bytes + metadata_bytes
    vector_fraction = nif_vector_bytes / baseline_bytes
    metadata_fraction = metadata_bytes / baseline_bytes
    total_fraction = total_bytes / baseline_bytes
    effective_reduction = baseline_bytes / total_bytes
    target_fraction = 1 / FLASH_TO_CHANNEL_BANDWIDTH

    scale = 2
    width, height = 1600, 900
    canvas = Image.new("RGB", (width * scale, height * scale), "white")
    draw = ImageDraw.Draw(canvas)

    def rectangle(box, color, radius=0):
        coords = tuple(round(value * scale) for value in box)
        if radius:
            draw.rounded_rectangle(coords, radius * scale, fill=color)
        else:
            draw.rectangle(coords, fill=color)

    def line(points, color, stroke=1):
        draw.line([(round(x * scale), round(y * scale)) for x, y in points],
                  fill=color, width=stroke * scale)

    def label(x, y, value, size=22, color="#172033", bold=False, anchor="la"):
        draw.text((round(x * scale), round(y * scale)), value,
                  font=font(size * scale, bold), fill=color, anchor=anchor)

    label(88, 67, "NiF의 7.5배 절감, 메타데이터를 더하면?", 39, bold=True)
    label(88, 124, "SpaceV 10M · 전체 벡터 전송량을 1×로 정규화", 23, "#596579")

    rectangle((88, 181, 1512, 290), "#F3F6FA", 17)
    label(118, 204, "벡터만 전송", 22, "#3676AD", True)
    label(118, 239, "7.5× 절감", 29, "#3676AD", True)
    label(580, 204, "벡터 + 태그 메타데이터", 22, "#CF6732", True)
    label(580, 239, f"{effective_reduction:.2f}× 절감", 29, "#CF6732", True)
    label(1090, 204, "대역폭 격차", 22, "#475569", True)
    label(1090, 239, "5×", 29, "#475569", True)

    left, right = 385, 1400
    top, bottom = 361, 699
    x = lambda fraction: left + (right - left) * fraction

    rectangle((left, top, x(target_fraction), bottom), "#ECF7F2")
    for tick in (0, 0.2, 0.4, 0.6, 0.8, 1.0):
        pos = x(tick)
        line([(pos, top), (pos, bottom)], "#DCE3EA", 2)
        label(pos, bottom + 23, f"{tick:.1f}×", 18, "#64748B", anchor="ma")
    label(x(target_fraction) + 12, top - 32, "5배 격차를 메우는 목표: 0.20× 이하",
          19, "#287953", True)
    line([(x(target_fraction), top - 5), (x(target_fraction), bottom)],
         "#2A8D5D", 4)

    rows = (
        ("기존 벡터 전송", 419, 1.0, "#7D8B9A", "1.00×", "6.27 GB"),
        ("NiF 벡터 전송", 525, vector_fraction, "#629AC9", f"{vector_fraction:.3f}×", "0.84 GB"),
        ("NiF + 메타데이터", 631, total_fraction, "#E78050", f"{total_fraction:.3f}×", "2.39 GB"),
    )
    for title, cy, fraction, color, multiple, gigabytes in rows:
        label(348, cy, title, 23, "#243044", True, "ra")
        rectangle((left, cy - 28, x(fraction), cy + 28), color, 7)
        if title == "NiF 벡터 전송":
            label(x(fraction) - 10, cy - 10, multiple, 20, "white", True, "ra")
            label(x(fraction) - 10, cy + 16, gigabytes, 15, "white", False, "ra")
        else:
            label(x(fraction) + 15, cy - 12, multiple, 24, color, True)
            label(x(fraction) + 15, cy + 17, gigabytes, 17, "#64748B")

    label(385, 772, f"NiF 벡터 {vector_fraction:.3f}×  +  메타데이터 {metadata_fraction:.3f}×"
          f"  =  총 {total_fraction:.3f}×", 22, "#3C4858", True)
    label(385, 806, "0.20× 목표를 초과하므로 채널 병목이 다시 나타날 수 있음", 21,
          "#B6532D", True)
    label(88, 860, "추정치: 60.27M 벡터 참조 × 104 B, 모든 posting의 packed metadata 1회 전송. 실제 NiF 트래픽 측정값은 아님.",
          17, "#64748B")

    canvas.save(OUT_PATH, optimize=True)
    print(OUT_PATH)


if __name__ == "__main__":
    main()
