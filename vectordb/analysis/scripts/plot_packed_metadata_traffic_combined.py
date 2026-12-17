#!/usr/bin/env python3
"""Plot the three packed ISP traffic ratios on shared numeric axes."""

import math

import plotly.graph_objects as go
from PIL import Image, ImageDraw

from plot_packed_metadata_traffic import (
    DATASETS, ROOT, SELECTIVITIES, font, load_rows,
)


def make_interactive(rows):
    figure = go.Figure()
    for name, label, color in DATASETS:
        selected = [rows[(name, value)] for value in SELECTIVITIES]
        ratios = [row["metadata_to_vector_ratio"] for row in selected]
        low = [row["p10_cluster_ratio"] for row in selected]
        high = [row["p90_cluster_ratio"] for row in selected]
        figure.add_trace(go.Scatter(
            name=label, x=SELECTIVITIES, y=ratios, mode="lines+markers",
            line=dict(color=color, width=3), marker=dict(size=10),
            error_y=dict(type="data", symmetric=False,
                         array=[hi - mid for hi, mid in zip(high, ratios)],
                         arrayminus=[mid - lo for mid, lo in zip(ratios, low)],
                         color=color, thickness=1.4, width=5),
            customdata=list(zip(low, high)),
            hovertemplate=("Selectivity: %{x:g}%<br>Aggregate: %{y:.2f}×"
                           "<br>Cluster P10–P90: %{customdata[0]:.2f}–"
                           "%{customdata[1]:.2f}×<extra>%{fullData.name}</extra>"),
        ))
    figure.update_layout(
        title=("Estimated ISP channel traffic with packed metadata"
               "<br><sup>Actual 10M posting-list sizes; expected vector survivors; "
               "whiskers show cluster P10–P90</sup>"),
        xaxis=dict(title="Selectivity", type="log", tickvals=SELECTIVITIES,
                   ticktext=[f"{value:g}%" for value in SELECTIVITIES],
                   range=[math.log10(0.39), math.log10(12.5)]),
        yaxis=dict(title="Metadata / vector-result bytes", type="log",
                   tickvals=[10, 30, 100, 300],
                   ticktext=["10×", "30×", "100×", "300×"],
                   range=[math.log10(7), math.log10(430)],
                   gridcolor="#E7ECF3"),
        template="plotly_white", width=1250, height=680,
        font=dict(family="Arial, sans-serif", size=17, color="#172033"),
        legend=dict(orientation="h", y=1.02, x=1, xanchor="right"),
        margin=dict(l=100, r=50, t=145, b=100),
    )
    figure.add_annotation(text="Both traffic terms are modeled; query transfer excluded.",
                          xref="paper", yref="paper", x=0.5, y=-0.16,
                          showarrow=False, font=dict(size=13, color="#5B6473"))
    figure.write_html(ROOT / "packed_isp_traffic_combined.html",
                      include_plotlyjs=True, full_html=True)


def make_png(rows):
    scale = 2
    canvas = Image.new("RGB", (1400 * scale, 770 * scale), "white")
    draw = ImageDraw.Draw(canvas)
    bold = font(29 * scale, bold=True)
    body = font(17 * scale)
    small = font(14 * scale)
    left, right = 145 * scale, 1280 * scale
    top, bottom = 190 * scale, 620 * scale
    x_min, x_max = math.log10(0.4), math.log10(12.5)
    y_min, y_max = math.log10(7), math.log10(430)

    def x_position(value):
        return left + (math.log10(value) - x_min) / (x_max - x_min) * (right - left)

    def y_position(value):
        return bottom - (math.log10(value) - y_min) / (y_max - y_min) * (bottom - top)

    draw.text((65 * scale, 34 * scale),
              "Estimated ISP channel traffic with packed metadata",
              font=bold, fill="#172033")
    draw.text((65 * scale, 85 * scale),
              "Actual 10M posting-list sizes; expected vector survivors; both axes logarithmic",
              font=body, fill="#5B6473")
    for index, (_, label, color) in enumerate(DATASETS):
        legend_x = (780 + index * 185) * scale
        draw.line((legend_x, 150 * scale, legend_x + 38 * scale, 150 * scale),
                  fill=color, width=6)
        draw.ellipse((legend_x + 15 * scale, 143 * scale,
                      legend_x + 29 * scale, 157 * scale), fill=color)
        draw.text((legend_x + 48 * scale, 137 * scale), label,
                  font=small, fill="#334155")

    for tick in (10, 30, 100, 300):
        y = round(y_position(tick))
        draw.line((left, y, right, y), fill="#E5EAF1", width=2)
        draw.text((84 * scale, y - 10 * scale), f"{tick}×",
                  font=small, fill="#64748B")
    draw.line((left, bottom, right, bottom), fill="#94A3B8", width=2)
    for selectivity in SELECTIVITIES:
        x = round(x_position(selectivity))
        draw.line((x, bottom, x, bottom + 8 * scale), fill="#94A3B8", width=2)
        text = f"{selectivity:g}%"
        box = draw.textbbox((0, 0), text, font=small)
        draw.text((x - (box[2] - box[0]) / 2, bottom + 15 * scale),
                  text, font=small, fill="#475569")
    for name, _, color in DATASETS:
        points = []
        for selectivity in SELECTIVITIES:
            row = rows[(name, selectivity)]
            x = round(x_position(selectivity))
            y = round(y_position(row["metadata_to_vector_ratio"]))
            upper = round(y_position(row["p90_cluster_ratio"]))
            lower = round(y_position(row["p10_cluster_ratio"]))
            draw.line((x, upper, x, lower), fill=color, width=3)
            draw.line((x - 7 * scale, upper, x + 7 * scale, upper), fill=color, width=3)
            draw.line((x - 7 * scale, lower, x + 7 * scale, lower), fill=color, width=3)
            points.append((x, y))
        draw.line([coordinate for point in points for coordinate in point],
                  fill=color, width=5, joint="curve")
        for x, y in points:
            draw.ellipse((x - 8 * scale, y - 8 * scale,
                          x + 8 * scale, y + 8 * scale),
                         fill=color, outline="white", width=2)
    draw.text((65 * scale, 690 * scale),
              "Point: aggregate expected ratio   |   Whisker: cluster P10–P90   |   23 B metadata per vector",
              font=small, fill="#334155")
    draw.text((65 * scale, 720 * scale),
              "Within-cluster codeword packing; selectivity applied uniformly; query transfer excluded.",
              font=small, fill="#64748B")
    canvas.save(ROOT / "packed_isp_traffic_combined.png", optimize=True)


if __name__ == "__main__":
    data = load_rows()
    make_interactive(data)
    make_png(data)
    print(ROOT / "packed_isp_traffic_combined.png")
    print(ROOT / "packed_isp_traffic_combined.html")
