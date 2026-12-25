"""Generate test media locally and verify byte-exact recovery in both modes."""

import hashlib
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest

import benchmark
import collection
import solo


def fixture(path, profile, options):
    subprocess.run([
        "ffmpeg", "-nostdin", "-loglevel", "error",
        "-f", "lavfi", "-i", "testsrc2=size=352x198:rate=24:duration=4",
        "-f", "lavfi", "-i", "anullsrc=r=44100:cl=stereo:d=4",
        "-map", "0:v:0", "-map", "1:a:0",
        "-c:v", "libx264", "-threads", "1", "-profile:v", profile,
        "-crf", "19", "-x264-params", options + ":cabac=1:slices=1",
        "-c:a", "aac", "-metadata", "comment=Preserve every byte",
        "-movflags", "+faststart", str(path),
    ], check=True)
    # An MP4 free box tests recovery of bytes that playback would ignore.
    tail = random.Random(255).randbytes(8192)
    with path.open("ab") as f:
        f.write((len(tail) + 8).to_bytes(4, "big") + b"free" + tail)


class ArchiveTests(unittest.TestCase):
    def test_score(self):
        for size, goal in [(80, True), (81, False), (79, True)]:
            row = dict(verified=True, solo=size, seven=100)
            self.assertEqual(benchmark.evaluate([row])["target_met"], goal)
        with self.assertRaises(ValueError):
            benchmark.evaluate([dict(verified=False, solo=1, seven=100)])

    def test_collection(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            movie = folder / "input.mp4"
            fixture(movie, "main", "ref=2:bframes=0:keyint=24")
            original = movie.read_bytes()
            archive = folder / "input.dd14"
            solo.pack(movie, archive, "quick")
            bundle = folder / "pair.ddset"
            collection.create(bundle, [archive, archive])
            self.assertLess(bundle.stat().st_size, 2 * archive.stat().st_size)
            expected = collection.digest(archive)
            archive.unlink()
            movie.unlink()
            member = collection.Member(bundle, 1)
            self.assertEqual(member.digest(), expected)
            solo.Reader(member).restore(movie)
            self.assertEqual(movie.read_bytes(), original)

    def test_round_trip(self):
        for profile, options in [("high", "ref=4:bframes=4:keyint=48"),
                                 ("main", "ref=2:bframes=0:keyint=24")]:
            with tempfile.TemporaryDirectory() as temp:
                folder = Path(temp)
                movie = folder / "input.mp4"
                fixture(movie, profile, options)
                original = movie.read_bytes()
                for mode in ("dense", "quick"):
                    with self.subTest(profile=profile, mode=mode):
                        archive = folder / (mode + ".dd14")
                        meta = solo.pack(movie, archive, mode)
                        self.assertEqual(movie.read_bytes(), original)
                        self.assertEqual(meta["sha"], hashlib.sha256(original).hexdigest())
                        self.assertLess(archive.stat().st_size, len(original))
                        parked = folder / "parked"
                        movie.rename(parked)
                        try:
                            self.check_archive(folder, archive, original)
                        finally:
                            parked.rename(movie)

    def check_archive(self, folder, archive, original):
        target = archive.with_suffix(".mp4")
        subprocess.run([sys.executable, "-B", solo.__file__, "restore",
                        str(archive), str(target)], check=True)
        self.assertEqual(target.read_bytes(), original)
        view = solo.Reader(archive)
        view.verify()
        for start in [0, len(original) // 2, len(original) - 8192, len(original),
                      *[p - 11 for p in view.starts if p >= 11]]:
            self.assertEqual(b"".join(view.read(start, 8192)), original[start:start+8192])
        with self.assertRaises(ValueError):
            view.restore(target)
        self.assertEqual(target.read_bytes(), original)
        with self.assertRaises(ValueError):
            list(view.read(-1, 1))
        for i in (0, 100, -1):
            data = bytearray(archive.read_bytes())
            data[i] ^= 1
            damaged = folder / "damaged.dd14"
            damaged.write_bytes(data)
            dest = folder / "rejected.mp4"
            with self.assertRaises(ValueError):
                solo.Reader(damaged).restore(dest)
            self.assertFalse(dest.exists())


if __name__ == "__main__":
    unittest.main()
