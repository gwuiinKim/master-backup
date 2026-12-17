#!/usr/bin/env python3
import argparse
import struct
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description="Compute overlap between SPTAG result bin and truth ibin.")
    parser.add_argument("--result-bin", required=True, type=Path)
    parser.add_argument("--truth-ibin", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--topk", type=int, default=10, help="Evaluate first topk from result")
    parser.add_argument("--truth-k", type=int, default=10, help="Use first truth-k IDs as GT set")
    parser.add_argument("--queries", type=int, default=None, help="Optional query limit")
    args = parser.parse_args()

    rb = args.result_bin.read_bytes()
    off = 0
    result_q, result_k = struct.unpack_from("<ii", rb, off)
    off += 8

    all_res = []
    for qi in range(result_q):
        cur = []
        for r in range(result_k):
            vid, _dist = struct.unpack_from("<if", rb, off)
            off += 8
            cur.append(vid)
        all_res.append(cur)

    tb = args.truth_ibin.read_bytes()
    truth_q, truth_k_full = struct.unpack_from("<ii", tb, 0)
    truth_off = 8

    eval_q = min(result_q, truth_q)
    if args.queries is not None:
        eval_q = min(eval_q, args.queries)

    lines = []
    lines.append("query\thits@topk(vs_truth_k)")
    total_hits = 0
    for qi in range(eval_q):
        gt = set(struct.unpack_from("<" + "i" * args.truth_k, tb, truth_off + qi * truth_k_full * 4))
        top = all_res[qi][: args.topk]
        hits = sum(1 for vid in top if vid in gt)
        total_hits += hits
        lines.append(f"{qi}\t{hits}")

    lines.append("")
    lines.append(f"total_hits={total_hits}/{eval_q * args.topk}")
    lines.append(f"ratio={total_hits / (eval_q * args.topk):.6f}")
    args.output.write_text("\n".join(lines) + "\n")
    print(f"wrote: {args.output}")


if __name__ == "__main__":
    main()
