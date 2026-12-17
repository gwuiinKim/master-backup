#!/usr/bin/env python3
import argparse
import csv
import re
import subprocess
from pathlib import Path
from typing import Optional

RECALL_PATTERN = re.compile(r"Recall10@10:\s*([0-9]*\.?[0-9]+)")
FIELDNAMES = [
    "search_internal_result_num",
    "recall10_at_10",
    "status",
    "return_code",
    "ini_file",
    "raw_line",
    "stderr",
]


def parse_recall(output: str) -> Optional[float]:
    matches = RECALL_PATTERN.findall(output)
    if not matches:
        return None
    return float(matches[-1])


def extract_search_internal_result_num(ini_path: Path) -> Optional[int]:
    m = re.search(r"-(\d+)\.ini$", ini_path.name)
    if not m:
        return None
    return int(m.group(1))


def run_one(ssdserving_path: Path, ini_path: Path, timeout: Optional[int]):
    cmd = [str(ssdserving_path), str(ini_path)]
    try:
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as e:
        return {
            "search_internal_result_num": extract_search_internal_result_num(ini_path),
            "ini_file": str(ini_path),
            "recall10_at_10": "",
            "return_code": "timeout",
            "status": "timeout",
            "raw_line": "",
            "stderr": (e.stderr or "").strip(),
        }

    full_output = (proc.stdout or "") + "\n" + (proc.stderr or "")
    recall = parse_recall(full_output)

    raw_line = ""
    for line in full_output.splitlines():
        if "Recall10@10:" in line:
            raw_line = line.strip()
            break

    return {
        "search_internal_result_num": extract_search_internal_result_num(ini_path),
        "ini_file": str(ini_path),
        "recall10_at_10": "" if recall is None else f"{recall:.6f}",
        "return_code": proc.returncode,
        "status": "ok" if (proc.returncode == 0 and recall is not None) else "failed",
        "raw_line": raw_line,
        "stderr": (proc.stderr or "").strip(),
    }


def load_existing_rows(csv_path: Path):
    if not csv_path.exists():
        return {}
    rows_by_num = {}
    with csv_path.open("r", newline="", encoding="utf-8") as f:
        reader = csv.DictReader(f)
        for row in reader:
            try:
                num = int(row["search_internal_result_num"])
            except (KeyError, TypeError, ValueError):
                continue
            rows_by_num[num] = row
    return rows_by_num


def save_rows(csv_path: Path, rows):
    ordered = sorted(rows, key=lambda r: int(r["search_internal_result_num"]))
    with csv_path.open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=FIELDNAMES)
        writer.writeheader()
        writer.writerows(ordered)


def run_dataset(
    base_dir: Path,
    dataset: str,
    ssdserving_path: Path,
    timeout: Optional[int],
    min_num: Optional[int],
    max_num: Optional[int],
    step: int,
):
    dataset_dir = base_dir / dataset
    ini_files = sorted(
        dataset_dir.glob(f"{dataset}-*.ini"),
        key=lambda p: extract_search_internal_result_num(p) if extract_search_internal_result_num(p) is not None else -1,
    )

    if min_num is not None:
        ini_files = [p for p in ini_files if extract_search_internal_result_num(p) is not None and extract_search_internal_result_num(p) >= min_num]
    if max_num is not None:
        ini_files = [p for p in ini_files if extract_search_internal_result_num(p) is not None and extract_search_internal_result_num(p) <= max_num]
    if step > 1 and ini_files:
        start = min_num if min_num is not None else extract_search_internal_result_num(ini_files[0])
        ini_files = [
            p
            for p in ini_files
            if extract_search_internal_result_num(p) is not None
            and (extract_search_internal_result_num(p) - start) % step == 0
        ]

    if not ini_files:
        raise FileNotFoundError(
            f"No ini files found in {dataset_dir} matching {dataset}-*.ini for range [{min_num}, {max_num}]"
        )

    out_csv = base_dir / f"{dataset}_recall_probe.csv"
    rows_by_num = load_existing_rows(out_csv)
    total = len(ini_files)
    for i, ini_path in enumerate(ini_files, start=1):
        result = run_one(ssdserving_path, ini_path, timeout)
        rows_by_num[int(result["search_internal_result_num"])] = result
        num = result["search_internal_result_num"]
        recall = result["recall10_at_10"] or "N/A"
        status = result["status"]
        print(f"[{dataset}] {i}/{total} num={num} recall={recall} status={status}")

    save_rows(out_csv, rows_by_num.values())
    print(f"Saved: {out_csv}")


def main():
    parser = argparse.ArgumentParser(
        description="Run ssdserving for recall_probing ini files and record Recall10@10."
    )
    parser.add_argument(
        "--base-dir",
        type=Path,
        default=Path("/home/gwuiinkim/vectordb/recall_probing"),
        help="Base recall_probing directory.",
    )
    parser.add_argument(
        "--ssdserving",
        type=Path,
        default=Path("/home/gwuiinkim/vectordb/SPTAG/Release/ssdserving"),
        help="Path to ssdserving binary.",
    )
    parser.add_argument(
        "--datasets",
        nargs="+",
        # default=["deep10m", "sift10m", "spacev10m"],
        default=["spacev10m"],
        help="Dataset folders under base-dir.",
    )
    parser.add_argument(
        "--timeout",
        type=int,
        default=None,
        help="Per-run timeout in seconds. Default: no timeout.",
    )
    parser.add_argument(
        "--min-num",
        type=int,
        default=None,
        help="Minimum SearchInternalResultNum to run (inclusive).",
    )
    parser.add_argument(
        "--max-num",
        type=int,
        default=None,
        help="Maximum SearchInternalResultNum to run (inclusive).",
    )
    parser.add_argument(
        "--step",
        type=int,
        default=1,
        help="Run interval for SearchInternalResultNum. Default: 1.",
    )

    args = parser.parse_args()

    if not args.ssdserving.exists():
        raise FileNotFoundError(f"ssdserving not found: {args.ssdserving}")
    if args.min_num is not None and args.max_num is not None and args.min_num > args.max_num:
        raise ValueError("--min-num must be <= --max-num")
    if args.step <= 0:
        raise ValueError("--step must be a positive integer")

    for dataset in args.datasets:
        run_dataset(
            args.base_dir,
            dataset,
            args.ssdserving,
            args.timeout,
            args.min_num,
            args.max_num,
            args.step,
        )


if __name__ == "__main__":
    main()
