#!/usr/bin/env python3
"""Compute selectivity-aware NiF + FANNS channel-reduction bounds.

Tags are sent for every candidate, and NiF-reduced vectors only for filter
survivors. This favors FANNS: vector traffic for rejected candidates would
further lower the effective reduction. The output contrasts four-tag packing
inside a 100-byte codeword with sending one 100-byte codeword per candidate.
"""

import csv
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1] / "packed_metadata_23b"
SELECTIVITIES = (0.5, 1, 5, 10, 20)
RAW_VECTOR_BYTES = 104.0  # SpaceV: 100-byte vector plus 4-byte ID
SIFT1B_VECTOR_BYTES = 132.0  # 128-byte UInt8 vector plus 4-byte ID
CODEWORD_BYTES = 100.0
TEN_TAGS_18_BIT_BYTES = 10 * 18 / 8
SIFT1B_PACKED_CODEWORD_BYTES = 128.0 / 5  # five 22.5-B tag payloads in 128 B
NIF_REDUCTION = 7.5
TARGET_REDUCTION = 5.0


def main():
    with (ROOT / "index_summary.csv").open(newline="") as source:
        summaries = {row["dataset"]: row for row in csv.DictReader(source)}
    summary = summaries["spacev"]

    metadata_per_candidate = (
        int(summary["metadata_bytes"]) / int(summary["vector_references"])
    )
    scenarios = {
        "spacev_packed_4_tags_per_codeword": (RAW_VECTOR_BYTES, metadata_per_candidate),
        "spacev_one_codeword_per_candidate": (RAW_VECTOR_BYTES, CODEWORD_BYTES),
        "spacev_ten_18bit_tags_per_candidate": (RAW_VECTOR_BYTES, TEN_TAGS_18_BIT_BYTES),
        "sift1b_packed_codeword_ideal": (SIFT1B_VECTOR_BYTES, SIFT1B_PACKED_CODEWORD_BYTES),
        "sift10m_packed_codeword_empirical": (
            SIFT1B_VECTOR_BYTES,
            float(summaries["sift"]["metadata_bytes_per_vector"]),
        ),
        "sift1b_ten_18bit_tags_per_candidate": (SIFT1B_VECTOR_BYTES, TEN_TAGS_18_BIT_BYTES),
    }
    rows = []
    for scenario, (raw_vector_bytes, metadata_bytes) in scenarios.items():
        for selectivity in SELECTIVITIES:
            survivor_fraction = selectivity / 100
            nif_vector_bytes = survivor_fraction * raw_vector_bytes / NIF_REDUCTION
            total_channel_bytes = metadata_bytes + nif_vector_bytes
            metadata_budget = raw_vector_bytes / TARGET_REDUCTION - nif_vector_bytes
            rows.append({
                "metadata_transport": scenario,
                "selectivity_percent": selectivity,
                "baseline_vector_bytes_per_candidate": raw_vector_bytes,
                "metadata_bytes_per_candidate": metadata_bytes,
                "nif_vector_bytes_per_candidate": nif_vector_bytes,
                "total_channel_bytes_per_candidate": total_channel_bytes,
                "total_channel_fraction_of_baseline": total_channel_bytes / raw_vector_bytes,
                "effective_reduction": raw_vector_bytes / total_channel_bytes,
                "metadata_budget_for_5x_bytes": metadata_budget,
                "metadata_reduction_needed_for_5x_percent": max(
                    0.0, (1 - metadata_budget / metadata_bytes) * 100
                ),
            })

    output = ROOT / "nif_fanns_effective_reduction.csv"
    with output.open("w", newline="") as destination:
        writer = csv.DictWriter(destination, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)
    print(output)


if __name__ == "__main__":
    main()
