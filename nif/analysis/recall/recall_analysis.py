#!/usr/bin/env python3
import argparse
import csv
import datetime as dt
import re
import subprocess
from pathlib import Path
from typing import List, Optional


RECALL_PATTERN = re.compile(r"Recall@10\s*:\s*([0-9]*\.?[0-9]+)")
PARAM_PATTERN = re.compile(r"^(\s*SearchInternalResultNum\s*=\s*)(\d+)(\s*)$", re.IGNORECASE)


def parse_values(raw: str) -> List[int]:
    values = []
    for token in raw.split(","):
        token = token.strip()
        if not token:
            continue
        value = int(token)
        if value <= 0:
            raise ValueError(f"SearchInternalResultNum must be > 0, got: {value}")
        values.append(value)
    if not values:
        raise ValueError("No SearchInternalResultNum values were provided.")
    return values


def update_search_internal_result_num(ini_text: str, value: int) -> str:
    updated = False
    out_lines = []
    for line in ini_text.splitlines(keepends=True):
        match = PARAM_PATTERN.match(line.rstrip("\n"))
        if match:
            prefix, _, suffix = match.groups()
            newline = "\n" if line.endswith("\n") else ""
            out_lines.append(f"{prefix}{value}{suffix}{newline}")
            updated = True
        else:
            out_lines.append(line)

    if not updated:
        raise RuntimeError("SearchInternalResultNum key not found in ini file.")
    return "".join(out_lines)


def parse_recall_at_10(output: str) -> Optional[float]:
    matches = RECALL_PATTERN.findall(output)
    if not matches:
        return None
    return float(matches[-1])


def run_once(ssdserving_path: Path, ini_path: Path, timeout_sec: int) -> str:
    proc = subprocess.run(
        [f"./{ssdserving_path.name}", ini_path.name],
        cwd=ssdserving_path.parent,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=timeout_sec,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"ssdserving exited with code {proc.returncode}.\n"
            f"--- output ---\n{proc.stdout}"
        )
    return proc.stdout


def append_csv(csv_path: Path, rows: List[dict]) -> None:
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    write_header = not csv_path.exists()
    with csv_path.open("a", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(
            f,
            fieldnames=[
                "timestamp",
                "search_internal_result_num",
                "recall_at_10",
            ],
        )
        if write_header:
            writer.writeheader()
        writer.writerows(rows)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Sweep SearchInternalResultNum and collect Recall@10 from ssdserving output."
    )
    parser.add_argument(
        "--ini",
        default="/home/gwuiinkim/vectordb/SPTAG/Release/sift1m.ini",
        help="Path to ini file (default: %(default)s)",
    )
    parser.add_argument(
        "--ssdserving",
        default="/home/gwuiinkim/vectordb/SPTAG/Release/ssdserving",
        help="Path to ssdserving binary (default: %(default)s)",
    )
    parser.add_argument(
        "--values",
        default="10,20,40,80,120",
        help="Comma-separated SearchInternalResultNum values (default: %(default)s)",
    )
    parser.add_argument(
        "--output",
        default="/home/gwuiinkim/vectordb/analysis/recall_results.csv",
        help="CSV output path (default: %(default)s)",
    )
    parser.add_argument(
        "--timeout",
        type=int,
        default=600,
        help="Timeout seconds per run (default: %(default)s)",
    )
    parser.add_argument(
        "--keep-ini-changes",
        action="store_true",
        help="Do not restore the original ini file after the experiment.",
    )

    args = parser.parse_args()

    ini_path = Path(args.ini).resolve()
    ssdserving_path = Path(args.ssdserving).resolve()
    output_csv = Path(args.output).resolve()
    values = parse_values(args.values)

    if not ini_path.exists():
        raise FileNotFoundError(f"INI file not found: {ini_path}")
    if not ssdserving_path.exists():
        raise FileNotFoundError(f"ssdserving not found: {ssdserving_path}")
    if not ssdserving_path.is_file():
        raise RuntimeError(f"ssdserving path is not a file: {ssdserving_path}")

    original_ini = ini_path.read_text(encoding="utf-8")
    rows = []

    try:
        for value in values:
            print(f"[RUN] SearchInternalResultNum={value}")
            updated_ini = update_search_internal_result_num(original_ini, value)
            ini_path.write_text(updated_ini, encoding="utf-8")

            output = run_once(ssdserving_path, ini_path, args.timeout)
            recall = parse_recall_at_10(output)
            if recall is None:
                raise RuntimeError(
                    f"Recall@10 not found for SearchInternalResultNum={value}.\n"
                    f"--- output ---\n{output}"
                )

            row = {
                "timestamp": dt.datetime.now().isoformat(timespec="seconds"),
                "search_internal_result_num": value,
                "recall_at_10": f"{recall:.6f}",
            }
            rows.append(row)
            print(f"[OK ] SearchInternalResultNum={value}, Recall@10={recall:.6f}")

        append_csv(output_csv, rows)
        print(f"\nSaved {len(rows)} rows to: {output_csv}")

    finally:
        if not args.keep_ini_changes:
            ini_path.write_text(original_ini, encoding="utf-8")
            print(f"Restored original ini: {ini_path}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
