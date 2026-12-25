"""Experimental shared storage for trusted Solo 14 archives.

Members retain the exact original .dd14 stream and can be read without
extracting either an archive or an MP4. No source paths are stored.
"""
import argparse
import hashlib
import io
import json
import lzma
import os
import sys
import tempfile
from bisect import bisect_right
from pathlib import Path
from solo import Reader, check, sha, integer, u32, inflate, LIMIT

MAGIC = b"DDSET014"


def segments(path):
    """Keep interleaved sound and metadata separate from each picture group."""
    reader = Reader(path)
    with path.open("rb") as src:
        yield src.read(8)
        for off, _, entry in reader.parts:
            check(src.tell() == off, "bad group offset")
            data = src.read(entry["stored"])
            check(sha(data) == entry["payload_sha"], "damaged group")
            if entry["method"] == "cabac":
                n = 4 + integer(data[:4])
                check(4 < n < len(data), "invalid interleaving")
                yield data[:n]
                yield data[n:]
            else:
                yield data
        yield src.read()


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def create(dest, paths):
    check(paths and not dest.exists(), "need input archives and a new destination")
    seen = {}
    entries = []
    with tempfile.TemporaryDirectory(dir=dest.parent) as td:
        tmp = Path(td) / "bundle"
        with tmp.open("xb") as out:
            out.write(MAGIC)
            for path in paths:
                pieces = []
                expected = digest(path)
                for data in segments(path):
                    key = (len(data), sha(data))
                    if key not in seen:
                        seen[key] = out.tell()
                        out.write(data)
                    pieces.append([seen[key], len(data)])
                entries.append(dict(name=path.name, sha256=expected, pieces=pieces))
            table = lzma.compress(json.dumps(entries, separators=(",", ":")).encode())
            check(len(table) < LIMIT, "index too large")
            out.write(table + u32(len(table)) + hashlib.sha256(table).digest())
        # Confirm exact recovery of every input archive before publishing.
        for i, path in enumerate(paths):
            movie = Member(tmp, i)
            check(movie.digest() == entries[i]["sha256"] == digest(path),
                  "source changed or reassembly failed")
        os.link(tmp, dest)


def index(path):
    with path.open("rb") as src:
        check(src.read(8) == MAGIC, "wrong collection format")
        src.seek(-36, 2)
        n = integer(src.read(4))
        expected = src.read(32)
        check(0 < n < LIMIT, "bad index size")
        end = src.seek(-36-n, 2)
        data = src.read(n)
        check(hashlib.sha256(data).digest() == expected, "damaged collection index")
    rows = json.loads(inflate(data))
    for entry in rows:
        check(entry["pieces"] and all(off >= 8 and 0 < size <= LIMIT + 36 and
              off + size <= end for off, size in entry["pieces"]), "invalid extent")
    return rows


class Stream(io.RawIOBase):
    def __init__(self, member):
        self.member = member
        self.src = member.path.open("rb")
        self.pos = 0

    def close(self):
        if not self.closed:
            self.src.close()
        super().close()

    def seekable(self):
        return True

    def readable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, off, whence=0):
        check(whence in (0, 1, 2), "bad seek")
        pos = (0, self.pos, self.member.size)[whence] + off
        check(pos >= 0, "negative offset")
        self.pos = pos
        return pos

    def read(self, n=-1):
        m = self.member
        stop = m.size if n is None or n < 0 else min(self.pos+n, m.size)
        data = bytearray()
        while self.pos < stop:
            i = bisect_right(m.starts, self.pos)-1
            off, size = m.parts[i]
            delta = self.pos - m.starts[i]
            count = min(size-delta, stop-self.pos)
            self.src.seek(off+delta)
            part = self.src.read(count)
            check(len(part) == count, "short read")
            data.extend(part)
            self.pos += count
        return bytes(data)


class Member:
    def __init__(self, path, number):
        self.path = path
        rows = index(path)
        check(0 <= number < len(rows), "invalid member number")
        row = rows[number]
        self.stem = Path(row["name"]).stem
        self.expected = row["sha256"]
        self.parts = row["pieces"]
        self.starts = []
        self.size = 0
        for _, length in self.parts:
            self.starts.append(self.size)
            self.size += length

    def open(self, mode):
        check(mode == "rb", "read only")
        return Stream(self)

    def stat(self):
        return self.path.stat()

    def digest(self):
        h = hashlib.sha256()
        with self.open("rb") as src:
            while data := src.read(1024*1024):
                h.update(data)
        return h.hexdigest()


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=["create", "list", "verify", "restore", "preview"])
    cli.add_argument("collection", type=Path)
    cli.add_argument("args", nargs="*")
    a = cli.parse_args()
    if a.action == "create":
        create(a.collection, list(map(Path, a.args)))
        print("All input archives matched byte for byte.")
    elif a.action == "list" and not a.args:
        for i, row in enumerate(index(a.collection)):
            print(i, json.dumps(row["name"]))
    elif len(a.args) == (2 if a.action == "restore" else 1) and a.action != "list":
        movie = Member(a.collection, int(a.args[0]))
        if a.action == "preview":
            from preview import play
            play(movie)
        elif a.action == "restore":
            Reader(movie).restore(Path(a.args[1]))
        else:
            check(movie.digest() == movie.expected, "damaged member")
            Reader(movie).verify()
            print("Verified archive and movie.")
    else:
        cli.error("create takes .dd14 files, list takes no arguments, all other actions need a member number and restore also needs a new MP4 path")


if __name__ == "__main__":
    main()
