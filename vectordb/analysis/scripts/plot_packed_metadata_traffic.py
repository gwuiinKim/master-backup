#!/usr/bin/env python3
"""Draw the 23 B packed ISP metadata-to-vector traffic comparison."""

import csv
import math
from pathlib import Path

import plotly.graph_objects as go
from plotly.subplots import make_subplots
from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parents[1] / "packed_metadata_23b"
CSV_PATH = ROOT / "traffic.csv"
DATASETS = (
    ("sift", "SIFT", "#2563EB"),
    ("deep", "Deep", "#D9485F"),
    ("spacev", "SPACEV1B", "#0F766E"),
)
SELECTIVITIES = (0.5, 1, 5, 10)
TICKS = (10, 30, 100, 300)


def load_rows():
    with CSV_PATH.open(newline="") as source:
        rows = list(csv.DictReader(source))
    return {
        (row["dataset"], float(row["selectivity_percent"])): {
            key: float(value) for key, value in row.items()
            if key not in ("dataset", "selectivity_percent")
        }
        for row in rows
    }


def make_interactive(rows):
    figure = make_subplots(rows=1, cols=3, shared_yaxes=True,
                           subplot_titles=[item[1] for item in DATASETS],
                           horizontal_spacing=0.055)
    for column, (name, label, color) in enumerate(DATASETS, start=1):
        selected = [rows[(name, value)] for value in SELECTIVITIES]
        ratios = [row["metadata_to_vector_ratio"] for row in selected]
        low = [row["p10_cluster_ratio"] for row in selected]
        high = [row["p90_cluster_ratio"] for row in selected]
        figure.add_trace(go.Scatter(
            x=[f"{value:g}%" for value in SELECTIVITIES], y=ratios,
            mode="lines+markers+text", text=[f"{value:.1f}×" for value in ratios],
            textposition="top center", textfont=dict(size=12, color=color),
            line=dict(color=color, width=3), marker=dict(size=10),
            error_y=dict(type="data", symmetric=False,
                         array=[hi - mid for hi, mid in zip(high, ratios)],
                         arrayminus=[mid - lo for lo, mid in zip(low, ratios)],
                         color=color, thickness=1.5, width=6),
            customdata=list(zip(low, high)),
            hovertemplate=("Selectivity: %{x}<br>Aggregate: %{y:.2f}×"
                           "<br>Cluster P10–P90: %{customdata[0]:.2f}–"
                           "%{customdata[1]:.2f}×<extra></extra>"),
            showlegend=False,
        ), row=1, col=column)
        figure.update_xaxes(title_text="Selectivity", row=1, col=column,
                            showline=True, linecolor="#94A3B8")
        figure.update_yaxes(type="log", range=[math.log10(7), math.log10(430)],
                            tickvals=TICKS, ticktext=[f"{v}×" for v in TICKS],
                            showgrid=True, gridcolor="#E7ECF3", row=1,
                            col=column)
    figure.update_yaxes(title_text="Metadata / vector-result bytes", row=1, col=1)
    figure.update_layout(
        title=("Estimated packed ISP channel traffic<br><sup>Actual 10M posting-list sizes; "
               "modeled 23 B metadata and selectivity-based vector return; log y-axis</sup>"),
        width=1450, height=600, template="plotly_white",
        margin=dict(l=90, r=35, t=110, b=95),
        font=dict(family="Arial, sans-serif", size=15, color="#172033"),
    )
    figure.add_annotation(text="Vector return = expected survivors × (syndrome + 4 B); query transfer excluded.",
                          xref="paper", yref="paper", x=0.5, y=-0.18,
                          showarrow=False, font=dict(size=12, color="#5B6473"))
    figure.write_html(ROOT / "packed_isp_traffic.html", include_plotlyjs=True,
                      full_html=True)


def font(size, bold=False):
    face = "DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf"
    return ImageFont.truetype(face, size)


def centered(draw, xy, value, face, fill):
    box = draw.textbbox((0, 0), value, font=face)
    draw.text((xy[0] - (box[2] - box[0]) / 2, xy[1]), value,
              font=face, fill=fill)


def make_png(rows):
    scale = 2
    canvas = Image.new("RGB", (1680 * scale, 700 * scale), "white")
    draw = ImageDraw.Draw(canvas)
    title = font(28 * scale, bold=True)
    body = font(17 * scale)
    small = font(13 * scale)
    label = font(17 * scale, bold=True)

    draw.text((70 * scale, 34 * scale), "Estimated packed ISP channel traffic",
              font=title, fill="#172033")
    draw.text((70 * scale, 82 * scale),
              "Metadata bytes / vector-result bytes, using actual 10M posting-list sizes",
              font=body, fill="#5B6473")

    top, bottom = 165 * scale, 555 * scale
    y_min, y_max = math.log10(7), math.log10(430)

    def y_position(value):
        return bottom - (math.log10(value) - y_min) / (y_max - y_min) * (bottom - top)

    for panel, (name, dataset_label, color) in enumerate(DATASETS):
        left = (92 + panel * 530) * scale
        right = left + 460 * scale
        positions = [left + (55 + index * 117) * scale for index in range(4)]

        centered(draw, ((left + right) / 2, 121 * scale), dataset_label,
                 label, color)
        for tick in TICKS:
            y = round(y_position(tick))
            draw.line((left, y, right, y), fill="#E5EAF1", width=2)
            if panel == 0:
                box = draw.textbbox((0, 0), f"{tick}×", font=small)
                draw.text((left - 12 * scale - box[2], y - 9 * scale),
                          f"{tick}×", font=small, fill="#64748B")
        draw.line((left, bottom, right, bottom), fill="#94A3B8", width=2)

        points = []
        for x, selectivity in zip(positions, SELECTIVITIES):
            row = rows[(name, selectivity)]
            middle = row["metadata_to_vector_ratio"]
            low = row["p10_cluster_ratio"]
            high = row["p90_cluster_ratio"]
            middle_y, low_y, high_y = [round(y_position(v)) for v in (middle, low, high)]
            draw.line((x, high_y, x, low_y), fill=color, width=3)
            draw.line((x - 8 * scale, high_y, x + 8 * scale, high_y), fill=color, width=3)
            draw.line((x - 8 * scale, low_y, x + 8 * scale, low_y), fill=color, width=3)
            points.append((x, middle_y))
            centered(draw, (x, 567 * scale), f"{selectivity:g}%", small, "#475569")
            centered(draw, (x, max(145 * scale, high_y - 29 * scale)),
                     f"{middle:.1f}×", small, color)
        draw.line([coordinate for point in points for coordinate in point],
                  fill=color, width=5, joint="curve")
        for x, y in points:
            draw.ellipse((x - 7 * scale, y - 7 * scale,
                          x + 7 * scale, y + 7 * scale), fill=color, outline="white",
                         width=2)

    draw.text((70 * scale, 620 * scale),
              "Point: aggregate expected ratio   |   Whisker: cluster P10–P90   |   Log y-axis",
              font=small, fill="#334155")
    draw.text((70 * scale, 647 * scale),
              "Both traffic terms are modeled; survivors are expected from selectivity; query transfer excluded.",
              font=small, fill="#64748B")
    canvas.save(ROOT / "packed_isp_traffic.png", optimize=True)


if __name__ == "__main__":
    data = load_rows()
    make_interactive(data)
    make_png(data)
    print(ROOT / "packed_isp_traffic.png")
    print(ROOT / "packed_isp_traffic.html")
