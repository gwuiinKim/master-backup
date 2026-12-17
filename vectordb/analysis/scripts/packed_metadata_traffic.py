#!/usr/bin/env python3
"""Estimate packed ISP channel bytes from actual SPTAG posting-list sizes.

The filter survivor count is an expectation (posting size times selectivity),
because the evaluation logs do not record per-posting filter outcomes.
"""

import argparse
import csv
import struct
from collections import Counter
from pathlib import Path


HEADER = struct.Struct("<4i")
POSTING = struct.Struct("<iHiH")
SELECTIVITIES = (0.5, 1, 5, 10, 20)
DATASETS = {
    "sift": {"dimension": 128, "source_bytes": 1, "page_limit": 16,
             "codeword_bytes": 128, "result_bytes": 20},
    "deep": {"dimension": 96, "source_bytes": 4, "page_limit": 12,
             "codeword_bytes": 192, "result_bytes": 28},
    "spacev": {"dimension": 100, "source_bytes": 1, "page_limit": 16,
               "codeword_bytes": 100, "result_bytes": 17},
}


def weighted_percentile(counts, fraction):
    target = int((sum(counts.values()) - 1) * fraction)
    seen = 0
    for value, frequency in sorted(counts.items()):
        seen += frequency
        if seen > target:
            return value
    raise ValueError("empty distribution")


def read_posting_sizes(path, config):
    sizes = Counter()
    clipped = 0
    with path.open("rb") as source:
        list_count, document_count, dimension, _ = HEADER.unpack(source.read(HEADER.size))
        if dimension != config["dimension"]:
            raise ValueError(f"{path}: dimension {dimension} != {config['dimension']}")
        records = source.read(list_count * POSTING.size)
    if len(records) != list_count * POSTING.size:
        raise ValueError(f"{path}: incomplete posting header")

    vector_info_bytes = dimension * config["source_bytes"] + 4
    for i in range(list_count):
        _, _, count, page_count = POSTING.unpack_from(records, i * POSTING.size)
        if count < 0:
            raise ValueError(f"{path}: negative posting size at {i}")
        # Match LoadingHeadInfo's limit for uncompressed posting lists.
        allowed = min(page_count, config["page_limit"]) * 4096 // vector_info_bytes
        effective_count = min(count, allowed)
        if effective_count != count:
            clipped += 1
        if effective_count:
            sizes[effective_count] += 1
    return list_count, document_count, clipped, sizes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-root", type=Path, default=Path("/mnt/vectordb/datasets"))
    parser.add_argument("--output-dir", type=Path,
                        default=Path("analysis/packed_metadata_23b"))
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)

    summary = []
    traffic = []
    for name, config in DATASETS.items():
        path = args.data_root / name / "10M/index/SPTAGFullList.bin"
        list_count, document_count, clipped, sizes = read_posting_sizes(path, config)
        codeword_bytes = config["codeword_bytes"]
        vectors_per_codeword = codeword_bytes // 23
        cluster_count = sum(sizes.values())
        vector_count = sum(size * frequency for size, frequency in sizes.items())
        metadata_bytes = sum(
            ((size + vectors_per_codeword - 1) // vectors_per_codeword)
            * codeword_bytes * frequency
            for size, frequency in sizes.items()
        )
        bytes_per_vector = Counter()
        for size, frequency in sizes.items():
            packed_bytes = ((size + vectors_per_codeword - 1)
                            // vectors_per_codeword) * codeword_bytes
            bytes_per_vector[packed_bytes / size] += frequency

        summary.append({
            "dataset": name,
            "index_lists": list_count,
            "documents": document_count,
            "nonempty_clusters": cluster_count,
            "vector_references": vector_count,
            "mean_vectors_per_cluster": vector_count / cluster_count,
            "p10_vectors_per_cluster": weighted_percentile(sizes, 0.1),
            "p50_vectors_per_cluster": weighted_percentile(sizes, 0.5),
            "p90_vectors_per_cluster": weighted_percentile(sizes, 0.9),
            "clipped_clusters": clipped,
            "vectors_per_codeword": vectors_per_codeword,
            "metadata_bytes": metadata_bytes,
            "metadata_bytes_per_vector": metadata_bytes / vector_count,
            "p10_metadata_bytes_per_vector": weighted_percentile(bytes_per_vector, 0.1),
            "p50_metadata_bytes_per_vector": weighted_percentile(bytes_per_vector, 0.5),
            "p90_metadata_bytes_per_vector": weighted_percentile(bytes_per_vector, 0.9),
        })
        for selectivity in SELECTIVITIES:
            survivor_fraction = selectivity / 100
            result_bytes = config["result_bytes"]
            # Sum the expectation over all postings; do not round each
            # fractional expected survivor up to one whole vector.
            expected_vector_bytes = vector_count * survivor_fraction * result_bytes
            traffic.append({
                "dataset": name,
                "selectivity_percent": selectivity,
                "metadata_bytes": metadata_bytes,
                "expected_vector_result_bytes": expected_vector_bytes,
                "metadata_to_vector_ratio": metadata_bytes / expected_vector_bytes,
                "p10_cluster_ratio": weighted_percentile(bytes_per_vector, 0.1)
                                     / (survivor_fraction * result_bytes),
                "p50_cluster_ratio": weighted_percentile(bytes_per_vector, 0.5)
                                     / (survivor_fraction * result_bytes),
                "p90_cluster_ratio": weighted_percentile(bytes_per_vector, 0.9)
                                     / (survivor_fraction * result_bytes),
            })

    for filename, rows in (("index_summary.csv", summary), ("traffic.csv", traffic)):
        with (args.output_dir / filename).open("w", newline="") as destination:
            writer = csv.DictWriter(destination, fieldnames=rows[0].keys())
            writer.writeheader()
            writer.writerows(rows)

    for row in summary:
        print(f"{row['dataset']}: {row['nonempty_clusters']:,} clusters, "
              f"{row['vector_references']:,} vector references, "
              f"mean {row['mean_vectors_per_cluster']:.2f}, "
              f"metadata {row['metadata_bytes_per_vector']:.2f} B/vector")
    for row in traffic:
        print(f"{row['dataset']:6} {row['selectivity_percent']:4g}% "
              f"{row['metadata_to_vector_ratio']:8.2f}x "
              f"(cluster P10-P90 {row['p10_cluster_ratio']:.2f}-"
              f"{row['p90_cluster_ratio']:.2f}x)")


if __name__ == "__main__":
    main()
