# Can I get my original Short back?

I tried DirectDrive on [200 Years](200%20Years%20-%20Short.mp4), one of my own YouTube Shorts. I wanted to be able to come back to this file for another edit. If the picture looked the same but the MP4 had changed, the test would fail.

This is a 12.35-second vertical video with 370 frames, 1080 × 1920 pixels, H.264 High at about 29.97 fps and AAC audio. The source is already compressed. It is one of the four videos used in development. This is a reproducible example on a known file, so independent tests on new footage are especially useful.

## The result

| File | Bytes | Bytes saved vs. original | Smaller than original | Smaller than 7-Zip |
| --- | ---: | ---: | ---: | ---: |
| Original MP4 | 16,648,344 | — | — | — |
| 7-Zip Ultra | 16,639,500 | 8,844 | 0.05% | — |
| Solo 12 Quick | 14,782,869 | 1,865,475 | 11.21% | 11.16% |
| Solo 12 Dense | 14,092,775 | 2,555,569 | 15.35% | 15.31% |

7-Zip saved only 8,844 bytes. Dense saved 2,555,569 bytes while preserving every byte on restore. All comparisons include the complete file, including audio, metadata, archive indexes and any embedded model. The installed programs are excluded.

For Papa's 20% challenge on this clip, the archive would have to fit in **13,311,600 bytes**. We still need to save **781,175 bytes** here. The [four-video result](README.md#how-we-measure-progress) is calculated separately.

## What it cost

| Mode | Pack and verify | Restore and compare | Range checks |
| --- | ---: | ---: | ---: |
| Dense | 84.375 s | 44.227 s | 3 |
| Quick | 56.129 s | 27.318 s | 32 |

One run per mode on an Apple Silicon Mac with 7-Zip 24.09. Packing includes a verification pass. The second timing includes writing the restored MP4, hashing it and the input, and running `cmp`. The subsequent range tests are outside those timings. Performance varies by system and workload.

For both modes the recovered MP4 matched the original byte for byte. The benchmark also extracted the 7-Zip archive and checked its SHA-256. A separate playback test of this Short decoded all 370 video frames through Quick's local preview server. Real-time playback speed was not measured.

## Repeat the test

[Build the helper](README.md#try-it-on-macos) and install the `7zz` command. Use the filename as supplied because 7-Zip stores its name in the archive. The original SHA-256 is

```text
16af1cf6a939d9e7eb99c11a7c6c23387f9290f3047d814199dd2bfa0cf45450
```

```sh
shasum -a 256 "200 Years - Short.mp4"
python3 -B benchmark.py --mode dense --seven 7zz "200 Years - Short.mp4"
python3 -B benchmark.py --mode quick --seven 7zz "200 Years - Short.mp4"
```

Both runs use `7zz a -t7z -mx=9` on a single file. The benchmark uses temporary files, checks the restored bytes, then reads ranges around group boundaries. It prints a per-file JSON record and a summary. The score is `100 × (7-Zip bytes − Solo bytes) / 7-Zip bytes`. A different 7-Zip build can change the baseline.

The [sample MP4](200%20Years%20-%20Short.mp4) is provided for testing. The project's software license excludes the video.
