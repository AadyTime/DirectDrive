"""Experimental exact MP4 storage. Only use trusted local files from this build."""

from pathlib import Path
import argparse, hashlib, json, lzma, os, struct, subprocess as sp, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from itertools import islice, chain
from bisect import bisect_right
from collections import OrderedDict, deque
from threading import RLock

HELPER = Path(__file__).resolve().with_name("solo")
MAGIC = b"DDSOLO14"
LIMIT = 96 * 1024 * 1024


def check(cond, msg):
    if not cond:
        raise ValueError(msg)


def u32(n):
    return struct.pack(">I", n)


def integer(data):
    return struct.unpack(">I", data)[0]


def sha(data):
    return hashlib.sha256(data).hexdigest()


def inflate(data):
    z = lzma.LZMADecompressor(memlimit=128 * 1024 * 1024)
    result = z.decompress(data, max_length=LIMIT)
    check(z.eof and not z.unused_data, "bad compressed segment")
    return result


def slices(path):
    report = json.loads(
        sp.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-protocol_whitelist",
                "file",
                "-f",
                "mov",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=codec_name,width,height,pix_fmt,field_order:packet=pos,size",
                "-of",
                "json",
                path.resolve(),
            ]
        )
    )
    s = report["streams"][0]
    check(
        s["codec_name"] == "h264"
        and s["pix_fmt"] == "yuv420p"
        and s.get("field_order") == "progressive"
        and s["width"] * s["height"] <= 4096 * 2304,
        "need 8-bit progressive H.264 4:2:0",
    )
    groups = []
    with path.open("rb") as f:
        config = sp.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-protocol_whitelist",
                "file",
                "-f",
                "mov",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=extradata",
                "-show_data",
                "-of",
                "json",
                path.resolve(),
            ]
        )
        hexdump = json.loads(config)["streams"][0]["extradata"]
        extra = b"".join(
            bytes.fromhex(line.split(": ", 1)[1].split("  ", 1)[0])
            for line in hexdump.splitlines()
            if ": " in line
        )
        check(
            7 <= len(extra) <= 65536 and extra[0] == 1 and extra[4] & 3 == 3,
            "need 4-byte AVC lengths",
        )
        prev = 0
        for p in report["packets"]:
            start = int(p["pos"])
            end = start + int(p["size"])
            check(start >= prev and end - start <= LIMIT, "unsupported packet layout")
            f.seek(start)
            payload = f.read(end - start)
            check(len(payload) == end - start, "short packet")
            k = count = 0
            while k < len(payload):
                n = integer(payload[k : k + 4])
                check(0 < n <= len(payload) - k - 4, "bad NAL length")
                typ = payload[k + 4] & 31
                if typ in (1, 5):
                    if typ == 5:
                        groups.append([])
                    check(
                        groups and n <= 8 * 1024**2,
                        "need IDR first and slices below 8 MiB",
                    )
                    groups[-1].append((start + k, n + 4))
                    count += 1
                k += n + 4
            check(count == 1, "need one slice per video sample")
            prev = end
    check(groups, "no AVC groups")
    return extra, groups


def ordered(pool, fn, jobs):
    """Keep a bounded sliding window while emitting groups in file order."""
    waiting = deque(pool.submit(fn, j) for j in islice(jobs, 3))
    while waiting:
        yield waiting.popleft().result()
        for j in islice(jobs, 1):
            waiting.append(pool.submit(fn, j))


def starter(path, extra, groups, lean):
    spans = list(islice(chain.from_iterable(groups), 32))
    data = bytearray()
    with path.open("rb") as f:
        for pos, n in spans:
            if len(data) + n > 32 * 1024 * 1024:
                break
            f.seek(pos)
            data.extend(f.read(n))
        else:
            return helper("train", (extra, b""), len(spans), data, lean)
    return bytes([128]) * (12480 if lean else 37696)


def helper(mode, config, num, data, lean=False):
    extra, seed = config
    header = u32(len(extra)) + extra + u32(num)
    dense = lean or len(seed) == 12480
    program = HELPER.with_name("solo-dense") if dense else HELPER
    return sp.check_output(
        [program, mode] + (["lean"] if dense else []), input=seed + header + data, timeout=1200, stderr=sp.PIPE
    )


def checkpoints(encoded, spans, data, start):
    # At these picture counts the decoder can stop and verify a prefix.
    ends = {1, 4, 12, 24, *range(48, len(spans), 24)}
    offsets = []
    cursor = 0
    for i, (pos, size) in enumerate(spans, 1):
        check(cursor + 5 <= len(encoded), "short coded record")
        field = cursor + 5 + encoded[cursor + 4]
        check(field + 4 <= len(encoded), "missing coded length")
        cursor = field + 4 + integer(encoded[field : field + 4]) + 3
        check(cursor <= len(encoded), "truncated record")
        if i in ends and i < len(spans):
            end = pos - start + size
            offsets.append([i, end, cursor, sha(memoryview(data)[:end])])
    check(cursor == len(encoded), "unused record bytes")
    return offsets


def encode(path, extra, chunk, skipped=0):
    start, end, spans = chunk
    check(0 < end - start < LIMIT and len(spans) <= 4096, "group too large")
    with path.open("rb") as source:
        source.seek(start)
        data = source.read(end - start)
    check(
        len(data) == end - start,
        "Input bytes changed or became unavailable. Keep the file fully downloaded, then retry.",
    )
    gaps = bytearray()
    other = bytearray()
    v = bytearray()
    cursor = 0
    for pos, n in spans:
        pos -= start
        gaps.extend(u32(pos - cursor))
        other.extend(data[cursor:pos])
        v.extend(data[pos : pos + n])
        cursor = pos + n
    other.extend(data[cursor:])
    if not spans:
        compressed = lzma.compress(data, preset=4)
        method = "header" if len(compressed) < len(data) else "raw"
        payload = compressed if method == "header" else data
        return (
            data,
            payload,
            dict(
                method=method,
                bytes=len(data),
                stored=len(payload),
                frames=0,
                sha=sha(data),
                payload_sha=sha(payload),
            ),
        )
    try:
        encoded = helper("pack", extra, len(spans), v)
    except sp.CalledProcessError as err:
        # Some dependent pictures cannot start a fresh parser. Keep the leading
        # picture verbatim among the interleaved bytes and retry the next one.
        if (
            skipped < 3
            and len(spans) <= 12
            and b"slice 0: unsupported slice" in err.stderr
        ):
            return encode(path, extra, (start, end, spans[1:]), skipped + 1)
        raise ValueError(f"unsupported slice at byte {start}") from err
    side = lzma.compress(gaps + other, preset=4)
    payload = u32(len(side)) + side + encoded
    method = "cabac"
    if len(payload) >= len(data):
        payload = data
        method = "raw"
    return (
        data,
        payload,
        dict(
            method=method,
            bytes=len(data),
            stored=len(payload),
            frames=len(spans),
            **({"skipped": skipped} if len(spans) <= 12 or skipped else {}),
            **({"prefix": checkpoints(encoded, spans, data, start)}
               if method == "cabac" and len(spans) > 12 else {}),
            picture=len(v),
            repacked=len(encoded),
            sha=sha(data),
            payload_sha=sha(payload),
        ),
    )


def decode(extra, entry, payload, stop=None):
    target, digest = entry["bytes"], entry["sha"]
    check(sha(payload) == entry["payload_sha"], "damaged group")
    if entry["method"] == "header":
        result = inflate(payload)
    elif entry["method"] == "raw":
        result = payload
    else:
        n = integer(payload[:4])
        other = inflate(payload[4 : 4 + n])
        num = entry["frames"]
        check(0 < num <= 4096 and 4 * num <= len(other), "bad frame table")
        take = num
        coded = payload[4 + n :]
        if stop is not None and 0 < stop < target:
            for frames, end, offset, signature in entry.get("prefix", []):
                if end >= stop:
                    check(0 < frames < num and stop <= end < target and
                          0 < offset < len(coded), "invalid prefix")
                    take, target, digest = frames, end, signature
                    coded = coded[:offset]
                    break
        v = helper("unpack", extra, take, coded)
        x = 0
        y = 4 * num
        result = bytearray()
        for (gap,) in struct.iter_unpack(">I", other[:4 * take]):
            check(y + gap <= len(other), "short side data")
            result.extend(other[y : y + gap])
            y += gap
            count = integer(v[x : x + 4]) + 4
            check(x + count <= len(v), "short AVC data")
            result.extend(v[x : x + count])
            x += count
        check(x == len(v), "unused AVC bytes")
        if take == num:
            result.extend(other[y:])
            for frames, end, offset, signature in entry.get("prefix", []):
                check(0 < frames < num and 0 < end < len(result) and
                      0 < offset < len(coded) and sha(memoryview(result)[:end]) == signature,
                      "bad checkpoint")
    check(
        len(result) == target and sha(result) == digest,
        "group failed reconstruction",
    )
    return result


class Reader:
    def __init__(self, path):
        self.path = path
        with path.open("rb") as f:
            check(f.read(8) == MAGIC, "wrong archive")
            f.seek(-36, 2)
            size = integer(f.read(4))
            digest = f.read(32)
            check(0 < size <= LIMIT, "bad index length")
            f.seek(-36 - size, 2)
            end = f.tell()
            index = f.read(size)
            check(hashlib.sha256(index).digest() == digest, "index damaged")
        self.meta = json.loads(inflate(index))
        self.extra = (
            bytes.fromhex(self.meta["config"]),
            bytes.fromhex(self.meta["seed"]),
        )
        check(len(self.extra[1]) in (12480, 37696), "wrong model size")
        self.stamp = self.state()
        self.cache = OrderedDict()
        self.cache_bytes = 0
        self.lock = RLock()
        self.parts = []
        off = 8
        start = 0
        for group in self.meta["groups"]:
            check(
                0 < group["bytes"] <= LIMIT and 0 < group["stored"] <= LIMIT,
                "group size",
            )
            self.parts.append((off, start, group))
            start += group["bytes"]
            off += group["stored"]
        check(off == end and start == self.meta["size"], "size mismatch")

        self.starts = [start for _, start, _ in self.parts]

    def state(self):
        st = self.path.stat()
        return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns

    def block(self, i, stop=None):
        expected = self.parts[i][2]["bytes"]
        need = min(stop, expected) if stop is not None else expected
        with self.lock:
            check(self.stamp == self.state(), "archive changed, reopen it")
            if i in self.cache and len(self.cache[i]) >= need:
                self.cache.move_to_end(i)
                return self.cache[i]
        data = self.uncached(i, need)
        with self.lock:
            check(self.stamp == self.state(), "archive changed, reopen it")
            if len(self.cache.get(i, b"")) < len(data) <= 12 * 1024**2:
                self.cache_bytes -= len(self.cache.pop(i, b""))
                while self.cache and (
                    self.cache_bytes + len(data) > 12 * 1024**2 or len(self.cache) >= 8
                ):
                    self.cache_bytes -= len(self.cache.popitem(last=False)[1])
                self.cache[i] = data
                self.cache_bytes += len(data)
        return data

    def uncached(self, i, stop=None):
        off, start, g = self.parts[i]
        with self.path.open("rb") as f:
            f.seek(off)
            payload = f.read(g["stored"])
        return decode(self.extra, g, payload, stop)

    def read(self, start=0, length=None):
        check(start >= 0 and (length is None or length >= 0), "negative range")
        end = (
            self.meta["size"]
            if length is None
            else min(self.meta["size"], start + length)
        )
        if end <= start:
            return
        for i in range(bisect_right(self.starts, start) - 1, len(self.parts)):
            _, base, g = self.parts[i]
            if base >= end:
                break
            if base + g["bytes"] <= start:
                continue
            yield self.block(i, end - base)[max(0, start - base) : end - base]

    def verify(self, dest=None):
        h = hashlib.sha256()
        with ThreadPoolExecutor(3) as pool:
            jobs = iter(range(len(self.parts)))
            for data in ordered(pool, self.uncached, jobs):
                if dest is not None:
                    dest.write(data)
                h.update(data)
        check(h.hexdigest() == self.meta["sha"], "file did not match")

    def restore(self, path):
        check(not path.exists(), "destination exists")
        with tempfile.TemporaryDirectory(dir=path.parent) as d:
            tmp = Path(d) / "movie"
            with tmp.open("xb") as out:
                self.verify(out)
            with tmp.open("rb") as f:
                check(
                    hashlib.file_digest(f, "sha256").hexdigest() == self.meta["sha"],
                    "write error",
                )
            os.link(tmp, path)


def pack(path, out, mode="quick", *, verify_to=None):
    check(not out.exists(), "destination exists")
    size = path.stat().st_size
    extra, groups = slices(path)
    check(mode in ("quick", "dense"), "unknown preset")
    lean = mode == "dense"
    seed = starter(path, extra, groups, lean)
    check(len(seed) == (12480 if lean else 37696), "invalid model")
    limit = 12 if mode == "quick" else 256
    groups = [g[i : i + limit] for g in groups for i in range(0, len(g), limit)]
    # The extra class and sign weights pay for themselves only when
    # reused often. A neutral suffix compresses to a few dozen bytes.
    if not lean and len(groups) < 16:
        seed = seed[:12480] + bytes([128]) * (37696 - 12480)
    bounds = [0] + [group[0][0] for group in groups] + [size]
    groups.insert(0, [])
    jobs = iter(zip(bounds, bounds[1:], groups))
    with tempfile.TemporaryDirectory(dir=out.parent) as d:
        tmp = Path(d) / "movie"
        entries = []
        h = hashlib.sha256()
        with tmp.open("xb") as f, ThreadPoolExecutor(3) as pool:
            f.write(MAGIC)
            for data, payload, entry in ordered(
                pool, lambda j: encode(path, (extra, seed), j), jobs
            ):
                h.update(data)
                f.write(payload)
                entries.append(entry)
            table = dict(
                mode=mode,
                config=extra.hex(),
                seed=seed.hex(),
                groups=entries,
                size=size,
                sha=h.hexdigest(),
            )
            index = lzma.compress(
                json.dumps(table, separators=(",", ":")).encode(), preset=4
            )
            f.write(index + u32(len(index)) + hashlib.sha256(index).digest())
        check(tmp.stat().st_size < size, "archive would expand, keep original")
        # A benchmark can keep the verified reconstruction for comparison.
        # Normal packing checks every byte without saving a second copy.
        if verify_to is None:
            Reader(tmp).verify()
        else:
            Reader(tmp).restore(verify_to)
        with path.open("rb") as f:
            check(
                hashlib.file_digest(f, "sha256").digest() == h.digest(),
                "Input bytes changed or became unavailable. Keep the file fully downloaded, then retry.",
            )
        os.link(tmp, out)
    return table


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument(
        "action",
        choices=["pack", "dense", "restore", "read", "verify", "info", "preview"],
    )
    cli.add_argument("input", type=Path)
    cli.add_argument("args", nargs="*")
    a = cli.parse_args()
    if a.action in ("pack", "dense") and len(a.args) == 1:
        pack(a.input, Path(a.args[0]), "quick" if a.action == "pack" else "dense")
    elif a.action == "restore" and len(a.args) == 1:
        Reader(a.input).restore(Path(a.args[0]))
    elif a.action == "preview" and not a.args:
        from preview import play

        play(a.input)
    elif a.action == "verify" and not a.args:
        Reader(a.input).verify()
        print("Verified")
    elif a.action == "info" and not a.args:
        print(json.dumps(Reader(a.input).meta, indent=2))
    elif a.action == "read" and len(a.args) <= 2:
        for data in Reader(a.input).read(*map(int, a.args)):
            sys.stdout.buffer.write(data)
    else:
        cli.error("Check arguments")
