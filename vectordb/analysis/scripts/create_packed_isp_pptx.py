#!/usr/bin/env /usr/bin/python3
"""Create an editable PowerPoint slide with custom logarithmic tick labels."""

import csv
import math
import socket
import subprocess
import tempfile
import time
from pathlib import Path

import uno
from com.sun.star.beans import PropertyValue
from com.sun.star.awt import Point, Size


ROOT = Path(__file__).resolve().parents[1] / "packed_metadata_23b"
OUTPUT = ROOT / "packed_isp_traffic_editable.pptx"
COLORS = {"sift": 0x2563EB, "deep": 0xD9485F, "spacev": 0x0F766E}
LABELS = {"sift": "SIFT", "deep": "Deep", "spacev": "SPACEV1B"}
SELECTIVITIES = (0.5, 1.0, 5.0, 10.0)
TICKS = (10, 30, 100, 300)


def property_value(name, value):
    item = PropertyValue()
    item.Name = name
    item.Value = value
    return item


def load_data():
    with (ROOT / "traffic.csv").open(newline="") as source:
        rows = list(csv.DictReader(source))
    return {(row["dataset"], float(row["selectivity_percent"])): row
            for row in rows}


def create_shapes(document, page, rows):
    # Slide units are hundredths of a millimetre; positions mirror the PNG.
    width, height = 28000, 15750
    page.Width, page.Height = width, height

    def shape(service, x, y, w, h):
        object_ = document.createInstance(f"com.sun.star.drawing.{service}")
        object_.Position = Point(round(x), round(y))
        object_.Size = Size(max(1, round(w)), max(1, round(h)))
        page.add(object_)
        return object_

    def text(value, x, y, w, h, size=14, color=0x172033, bold=False,
             align=None):
        object_ = shape("TextShape", x, y, w, h)
        object_.String = value
        object_.CharFontName = "Liberation Sans"
        object_.CharHeight = float(size)
        object_.CharColor = color
        object_.CharWeight = 150.0 if bold else 100.0
        object_.FillStyle = 0
        object_.LineStyle = 0
        if align is not None:
            object_.ParaAdjust = align
        return object_

    def line(x1, y1, x2, y2, color, thickness=25):
        object_ = shape("LineShape", x1, y1, x2 - x1, y2 - y1)
        object_.LineColor = color
        object_.LineWidth = thickness
        return object_

    def dot(x, y, radius, color):
        object_ = shape("EllipseShape", x - radius, y - radius,
                        radius * 2, radius * 2)
        object_.FillColor = color
        object_.LineColor = 0xFFFFFF
        object_.LineWidth = 18
        return object_

    text("Estimated ISP channel traffic with packed metadata",
         1300, 650, 25000, 700, size=26, bold=True)
    text("Actual 10M posting-list sizes; expected vector survivors; both axes logarithmic",
         1300, 1700, 25000, 500, size=15, color=0x5B6473)

    left, right = 2900, 25600
    top, bottom = 3900, 12600
    x_min, x_max = math.log10(0.4), math.log10(12.5)
    y_min, y_max = math.log10(7), math.log10(430)

    def xpos(value):
        return left + (math.log10(value) - x_min) / (x_max - x_min) * (right - left)

    def ypos(value):
        return bottom - (math.log10(value) - y_min) / (y_max - y_min) * (bottom - top)

    for index, (name, color) in enumerate(COLORS.items()):
        legend_x = 15100 + index * 3600
        line(legend_x, 3000, legend_x + 600, 3000, color, 55)
        dot(legend_x + 300, 3000, 110, color)
        text(LABELS[name], legend_x + 750, 2780, 3700, 500, size=14)

    for tick in TICKS:
        y = ypos(tick)
        line(left, y, right, y, 0xE5EAF1, 15)
        text(f"{tick}×", 750, y - 190, 1800, 390,
             size=14, color=0x64748B)
    line(left, bottom, right, bottom, 0x94A3B8, 22)

    for selectivity in SELECTIVITIES:
        x = xpos(selectivity)
        line(x, bottom, x, bottom + 150, 0x94A3B8, 22)
        text(f"{selectivity:g}%", x - 900, bottom + 230, 1800, 400,
             size=14, color=0x475569, align=3)

    for name, color in COLORS.items():
        points = []
        for selectivity in SELECTIVITIES:
            row = rows[(name, selectivity)]
            x = xpos(selectivity)
            y = ypos(float(row["metadata_to_vector_ratio"]))
            low = ypos(float(row["p10_cluster_ratio"]))
            high = ypos(float(row["p90_cluster_ratio"]))
            line(x, high, x, low, color, 30)
            line(x - 110, high, x + 110, high, color, 30)
            line(x - 110, low, x + 110, low, color, 30)
            points.append((x, y))
        for first, second in zip(points, points[1:]):
            line(*first, *second, color, 46)
        for x, y in points:
            dot(x, y, 155, color)

    text("Point: aggregate expected ratio   |   Whisker: cluster P10–P90   |   23 B metadata per vector",
         1300, 14000, 25000, 400, size=13, color=0x334155)
    text("Within-cluster codeword packing; selectivity applied uniformly; query transfer excluded.",
         1300, 14600, 25000, 400, size=12, color=0x64748B)


def main():
    rows = load_data()
    with tempfile.TemporaryDirectory(prefix="isp-pptx-") as profile:
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        process = subprocess.Popen([
            "libreoffice", "--headless", "--norestore", "--nodefault",
            "--nofirststartwizard", f"-env:UserInstallation=file://{profile}",
            f"--accept=socket,host=127.0.0.1,port={port};urp;StarOffice.ServiceManager",
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            local_context = uno.getComponentContext()
            resolver = local_context.ServiceManager.createInstanceWithContext(
                "com.sun.star.bridge.UnoUrlResolver", local_context)
            office_context = None
            for _ in range(80):
                try:
                    office_context = resolver.resolve(
                        f"uno:socket,host=127.0.0.1,port={port};urp;StarOffice.ComponentContext")
                    break
                except Exception:
                    time.sleep(0.1)
            if office_context is None:
                raise RuntimeError("LibreOffice UNO did not start")
            desktop = office_context.ServiceManager.createInstanceWithContext(
                "com.sun.star.frame.Desktop", office_context)
            document = desktop.loadComponentFromURL(
                "private:factory/simpress", "_blank", 0,
                (property_value("Hidden", True),))
            page = document.DrawPages.getByIndex(0)
            while page.Count:
                page.remove(page.getByIndex(0))
            create_shapes(document, page, rows)
            document.storeAsURL(uno.systemPathToFileUrl(str(OUTPUT)), (
                property_value("FilterName", "Impress MS PowerPoint 2007 XML"),
                property_value("Overwrite", True),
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
