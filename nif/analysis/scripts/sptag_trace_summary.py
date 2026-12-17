#!/usr/bin/env python3
import argparse
from collections import defaultdict
from pathlib import Path


def pct(values, p):
    if not values:
        return float("nan")
    arr = sorted(values)
    idx = int((len(arr) - 1) * p)
    idx = max(0, min(len(arr) - 1, idx))
    return arr[idx]


def load_postings(path):
    meta = {}
    postings = defaultdict(list)
    with path.open() as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) == 3:
                qid = int(parts[0])
                meta[qid] = (float(parts[1]), int(parts[2]))
            elif len(parts) == 4:
                qid = int(parts[0])
                rank = int(parts[1])
                posting_id = int(parts[2])
                head_dist = float(parts[3])
                postings[qid].append((rank, posting_id, head_dist))
    return meta, postings


def load_vectors(path):
    vectors = defaultdict(list)
    with path.open() as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            qid, posting_id, vector_id, dist = line.split("\t")
            vectors[(int(qid), int(posting_id))].append((int(vector_id), float(dist)))
    return vectors


def main():
    parser = argparse.ArgumentParser(description="Summarize SPTAG posting/vector traces.")
    parser.add_argument("--postings", required=True, type=Path)
    parser.add_argument("--vectors", required=True, type=Path)
    parser.add_argument("--prefix", required=True, type=Path, help="Output prefix path")
    parser.add_argument("--top-clusters", type=int, default=5)
    args = parser.parse_args()

    meta, postings = load_postings(args.postings)
    vectors = load_vectors(args.vectors)

    cluster_stats_path = Path(str(args.prefix) + "_cluster_stats.tsv")
    explained_path = Path(str(args.prefix) + "_explained.txt")
    vectors_sorted_path = Path(str(args.prefix) + "_vectors_sorted.tsv")
    postings_summary_path = Path(str(args.prefix) + "_postings_summary.txt")

    rows = []
    for qid, items in postings.items():
        for rank, posting_id, head_dist in items:
            cur = vectors.get((qid, posting_id), [])
            dists = [x[1] for x in cur]
            if cur:
                min_vid, min_dist = min(cur, key=lambda x: x[1])
                max_dist = max(dists)
            else:
                min_vid, min_dist, max_dist = -1, float("nan"), float("nan")
            rows.append(
                {
                    "query": qid,
                    "rank": rank,
                    "posting_id": posting_id,
                    "head_dist": head_dist,
                    "vector_cnt": len(cur),
                    "min_vec_dist": min_dist,
                    "min_vec_vid": min_vid,
                    "p50_vec_dist": pct(dists, 0.5),
                    "p90_vec_dist": pct(dists, 0.9),
                    "max_vec_dist": max_dist,
                }
            )

    rows.sort(key=lambda r: (r["query"], r["rank"]))

    with cluster_stats_path.open("w") as f:
        f.write(
            "query\trank\tposting_id\thead_dist\tvector_cnt\tmin_vec_dist\tmin_vec_vid\tp50_vec_dist\tp90_vec_dist\tmax_vec_dist\n"
        )
        for r in rows:
            f.write(
                f"{r['query']}\t{r['rank']}\t{r['posting_id']}\t{r['head_dist']:.1f}\t{r['vector_cnt']}\t"
                f"{r['min_vec_dist']:.1f}\t{r['min_vec_vid']}\t{r['p50_vec_dist']:.1f}\t{r['p90_vec_dist']:.1f}\t{r['max_vec_dist']:.1f}\n"
            )

    with vectors_sorted_path.open("w") as f:
        f.write("query_id\tposting_id\tvector_id\tdistance\n")
        sorted_vec_rows = []
        for (qid, posting_id), items in vectors.items():
            for vector_id, dist in items:
                sorted_vec_rows.append((qid, posting_id, dist, vector_id))
        sorted_vec_rows.sort(key=lambda x: (x[0], x[1], x[2]))
        for qid, posting_id, dist, vector_id in sorted_vec_rows:
            f.write(f"{qid}\t{posting_id}\t{vector_id}\t{dist:.1f}\n")

    # Compact global summary
    selected_counts = []
    min_head = []
    max_head = []
    limit_dists = []
    asc_count = 0
    for qid, items in postings.items():
        arr = sorted(items, key=lambda x: x[0])
        d = [x[2] for x in arr]
        selected_counts.append(len(arr))
        if d:
            min_head.append(d[0])
            max_head.append(d[-1])
        if qid in meta:
            limit_dists.append(meta[qid][0])
        if all(d[i] <= d[i + 1] for i in range(len(d) - 1)):
            asc_count += 1

    unique_counts = {}
    for c in selected_counts:
        unique_counts[c] = unique_counts.get(c, 0) + 1

    with postings_summary_path.open("w") as f:
        f.write(f"queries_with_trace={len(postings)}\n")
        f.write(f"selected_count_distribution={dict(sorted(unique_counts.items()))}\n")
        f.write(f"ascending_by_head_dist={asc_count}/{len(postings)}\n")
        f.write(f"min_head_dist_p50={pct(min_head, 0.5):.1f}, p90={pct(min_head, 0.9):.1f}, p99={pct(min_head, 0.99):.1f}\n")
        f.write(f"max_head_dist_p50={pct(max_head, 0.5):.1f}, p90={pct(max_head, 0.9):.1f}, p99={pct(max_head, 0.99):.1f}\n")
        f.write(f"limit_dist_p50={pct(limit_dists, 0.5):.1f}, p90={pct(limit_dists, 0.9):.1f}, p99={pct(limit_dists, 0.99):.1f}\n")

    lines = []
    lines.append("SPTAG trace summary")
    lines.append(f"postings={args.postings}")
    lines.append(f"vectors={args.vectors}")
    lines.append(f"queries={len(postings)}")
    lines.append("")
    for qid in sorted(postings):
        arr = sorted(postings[qid], key=lambda x: x[0])
        limit_dist = meta[qid][0] if qid in meta else float("nan")
        lines.append(f"Q{qid}: selected_clusters={len(arr)}, limit_dist={limit_dist:.1f}")
        lines.append(f"  top{args.top_clusters} clusters:")
        for rank, posting_id, head_dist in arr[: args.top_clusters]:
            rr = next(r for r in rows if r["query"] == qid and r["posting_id"] == posting_id)
            lines.append(
                f"    rank={rank:2d} pid={posting_id:7d} head={head_dist:8.1f} | "
                f"vecs={rr['vector_cnt']:4d} min={rr['min_vec_dist']:8.1f}(vid={rr['min_vec_vid']}) "
                f"p50={rr['p50_vec_dist']:8.1f} p90={rr['p90_vec_dist']:8.1f}"
            )
        qrows = [r for r in rows if r["query"] == qid]
        total_vec = sum(r["vector_cnt"] for r in qrows)
        best = min(qrows, key=lambda r: r["min_vec_dist"]) if qrows else None
        if best is not None:
            lines.append(
                f"  total_vectors={total_vec}, global_min={best['min_vec_dist']:.1f} "
                f"(pid={best['posting_id']}, vid={best['min_vec_vid']})"
            )
        lines.append("")

    explained_path.write_text("\n".join(lines) + "\n")

    print(f"wrote: {cluster_stats_path}")
    print(f"wrote: {vectors_sorted_path}")
    print(f"wrote: {postings_summary_path}")
    print(f"wrote: {explained_path}")


if __name__ == "__main__":
    main()
