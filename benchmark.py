"""Rerun one-file comparisons in temporary storage. Provide ffprobe, Python 3.11+ and 7zz."""

from pathlib import Path
import argparse, hashlib, subprocess as sp, tempfile, json, time
from solo import pack, Reader, check


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def compare(src, seven, mode):
    src = src.resolve()
    initial = digest(src)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        baseline = folder / "original.7z"
        archive = folder / "movie.dd12"
        restored = folder / "restored.mp4"
        sp.run(
            [seven, "a", "-t7z", "-mx=9", baseline, "--", src.name],
            cwd=src.parent,
            check=True,
            stdout=sp.DEVNULL,
        )
        with sp.Popen([seven, "x", "-so", baseline], stdout=sp.PIPE) as proc:
            d = hashlib.sha256()
            for b in iter(lambda: proc.stdout.read(1024**2), b""):
                d.update(b)
            check(proc.wait() == 0 and d.hexdigest() == initial, "7z mismatch")
        start = time.monotonic()
        meta = pack(src, archive, mode)
        mid = time.monotonic()
        reader = Reader(archive)
        reader.restore(restored)
        check(digest(restored) == initial and digest(src) == initial, "digest mismatch")
        sp.run(["cmp", src, restored], check=True)
        end = time.monotonic()
        with src.open("rb") as srcfile:
            for _, pos, g in reader.parts:
                startpos = max(0, pos - 17)
                srcfile.seek(startpos)
                check(
                    b"".join(reader.read(startpos, 4096)) == srcfile.read(4096),
                    "seek mismatch",
                )
        return dict(
            name=src.name,
            verified=True,
            bytes=meta["size"],
            seven=baseline.stat().st_size,
            solo=archive.stat().st_size,
            sha256=initial,
            pack_verify_s=round(mid - start, 3),
            restore_check_s=round(end - mid, 3),
            ranges_checked=len(reader.parts),
        )


def evaluate(rows):
    """Compute the byte-weighted result. All rows must pass byte recovery first."""
    if not rows or not all(row.get("verified") for row in rows):
        raise ValueError("Unverified result")
    baseline = sum(row["seven"] for row in rows)
    actual = sum(row["solo"] for row in rows)
    target = (4 * baseline) // 5
    return dict(
        files=len(rows),
        seven_bytes=baseline,
        archive_bytes=actual,
        percent_smaller=round((baseline - actual) * 100 / baseline, 4),
        target_bytes=target,
        remaining_bytes=max(0, actual - target),
        target_met=actual <= target,
    )


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("movies", nargs="+", type=Path)
    cli.add_argument("--seven", default="7zz")
    cli.add_argument("--mode", choices=["quick", "dense"], default="quick")
    args = cli.parse_args()
    rows = []
    for path in args.movies:
        result = compare(path, args.seven, args.mode)
        rows.append(result)
        print(json.dumps(result), flush=True)
    print(json.dumps(evaluate(rows)), flush=True)
