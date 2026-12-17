#!/usr/bin/env python3
"""Query-level channel accounting for controller-side FANNS metadata.

The script uses SearchInternalResultNum as the number of probed posting
clusters, then applies a supplied average vectors-per-cluster.  It reports
both query totals and metadata amortized over each surviving vector.
"""
from __future__ import annotations

import configparser
import csv
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "query_level_metadata_10tag"
SELECTIVITIES = (0.5, 1.0, 5.0, 10.0, 20.0)
NIF_REDUCTION = 7.5
TAG_BITS_PER_VECTOR = 10 * 18
IDEAL_TAG_BYTES = TAG_BITS_PER_VECTOR / 8  # Cross-vector bit packing.
ALIGNED_TAG_BYTES = 23.0  # ceil(180 / 8), if every vector starts a record.

# Values supplied for the query-level model. Vector bytes exclude an ID.
DATASETS = {
    "sift1b": {
        "vector_bytes": 128.0,
        "vectors_per_cluster": 60.0,
        "ini_pattern": "SPTAG/Release/evaluation/sift/sift10m-0.94-{s}.ini",
    },
    "deep1b": {
        "vector_bytes": 192.0,
        "vectors_per_cluster": 40.0,
        "ini_pattern": "SPTAG/Release/evaluation/deep/deep10m-0.94-{s}.ini",
    },
    "spacev1b": {
        "vector_bytes": 100.0,
        "vectors_per_cluster": 40.0,
        "ini_pattern": "SPTAG/Release/evaluation/spacev1b/spacev1b10m-0.94-{s}.ini",
    },
}


def selectivity_label(value: float) -> str:
    return str(int(value)) if value.is_integer() else str(value)


def ini_value(path: Path, key: str) -> float:
    parser = configparser.ConfigParser()
    parser.optionxform = str
    parser.read(path)
    return float(parser["SearchSSDIndex"][key])


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    rows = []
    inputs = []

    for dataset, spec in DATASETS.items():
        for selectivity_pct in SELECTIVITIES:
            label = selectivity_label(selectivity_pct)
            ini = ROOT.parent / spec["ini_pattern"].format(s=label)
            clusters = ini_value(ini, "SearchInternalResultNum")
            ini_selectivity = ini_value(ini, "Selectivity")
            if ini_selectivity != selectivity_pct:
                raise ValueError(f"{ini}: Selectivity={ini_selectivity}, expected {selectivity_pct}")

            vector_bytes = spec["vector_bytes"]
            candidates = clusters * spec["vectors_per_cluster"]
            survivor_fraction = selectivity_pct / 100.0
            survivors = candidates * survivor_fraction
            nif_vector_bytes = survivors * vector_bytes / NIF_REDUCTION
            raw_vector_bytes = candidates * vector_bytes
            nif_without_filter_bytes = candidates * vector_bytes / NIF_REDUCTION

            inputs.append({
                "dataset": dataset,
                "selectivity_percent": selectivity_pct,
                "ini": str(ini.relative_to(ROOT.parent)),
                "probed_clusters": int(clusters),
                "vectors_per_cluster": spec["vectors_per_cluster"],
                "candidate_vectors_per_query": candidates,
                "vector_bytes": vector_bytes,
            })

            for packing, tag_bytes in (("ideal_cross_vector_bitpack", IDEAL_TAG_BYTES),
                                       ("byte_aligned_per_vector", ALIGNED_TAG_BYTES)):
                metadata_bytes = candidates * tag_bytes
                total_channel_bytes = metadata_bytes + nif_vector_bytes
                rows.append({
                    "dataset": dataset,
                    "selectivity_percent": selectivity_pct,
                    "packing": packing,
                    "probed_clusters": int(clusters),
                    "vectors_per_cluster": spec["vectors_per_cluster"],
                    "candidate_vectors_per_query": candidates,
                    "expected_survivor_vectors": survivors,
                    "vector_bytes": vector_bytes,
                    "metadata_bytes_per_candidate": tag_bytes,
                    "metadata_bytes_per_query": metadata_bytes,
                    "nif_vector_bytes_per_query": nif_vector_bytes,
                    "total_channel_bytes_per_query": total_channel_bytes,
                    # Same candidate set: how controller FANNS compares to NiF alone.
                    "vs_unfiltered_nif_traffic_ratio": total_channel_bytes / nif_without_filter_bytes,
                    "vs_unfiltered_nif_traffic_delta_percent":
                        (total_channel_bytes / nif_without_filter_bytes - 1) * 100,
                    # Same candidate set: compare full original vector transfer.
                    "effective_reduction_vs_raw_vector": raw_vector_bytes / total_channel_bytes,
                    "total_channel_fraction_of_raw_vector": total_channel_bytes / raw_vector_bytes,
                    # Charge all candidate metadata to the vectors that pass the filter.
                    "metadata_bytes_per_survivor": metadata_bytes / survivors,
                    "total_channel_bytes_per_survivor": total_channel_bytes / survivors,
                    "raw_vector_equivalents_per_survivor": total_channel_bytes / survivors / vector_bytes,
                })

    for name, data in (("inputs.csv", inputs), ("channel_accounting.csv", rows)):
        with (OUT / name).open("w", newline="") as out:
            writer = csv.DictWriter(out, fieldnames=data[0].keys())
            writer.writeheader()
            writer.writerows(data)

    for row in rows:
        if row["packing"] == "ideal_cross_vector_bitpack":
            print(
                f"{row['dataset']:8} s={row['selectivity_percent']:4g}% "
                f"clusters={row['probed_clusters']:5} candidates={row['candidate_vectors_per_query']:8.0f} "
                f"meta={row['metadata_bytes_per_query']/1024:8.1f} KiB "
                f"nif-vector={row['nif_vector_bytes_per_query']/1024:7.1f} KiB "
                f"total={row['total_channel_bytes_per_query']/1024:8.1f} KiB "
                f"vs-NiF={row['vs_unfiltered_nif_traffic_ratio']:.3f}x "
                f"vs-raw={row['effective_reduction_vs_raw_vector']:.3f}x"
            )


if __name__ == "__main__":
    main()
