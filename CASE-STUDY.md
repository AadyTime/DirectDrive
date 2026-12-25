# Can I get my original Short back?

I tried DirectDrive on [200 Years](200%20Years%20-%20Short.mp4), one of my own YouTube Shorts. I wanted to be able to come back to this file for another edit. If the picture looked the same but the MP4 had changed, the test would fail.

This is a 12.35-second vertical video with 370 frames, 1080 × 1920 pixels, H.264 High at about 29.97 fps and AAC audio. The source is already compressed. It is one of the four videos used in development. This is a reproducible example on a known file, so independent tests on new footage are especially useful.

## The result

| File | Bytes | Bytes saved vs. original | Smaller than original | Smaller than 7-Zip |
| --- | ---: | ---: | ---: | ---: |
| Original MP4 | 16,648,344 | — | — | — |
| 7-Zip Ultra | 16,639,500 | 8,844 | 0.05% | — |
| Solo 14 Quick | 14,739,079 | 1,909,265 | 11.47% | 11.42% |
| Solo 14 Dense | 14,059,695 | 2,588,649 | 15.55% | 15.50% |

7-Zip saved only 8,844 bytes. Dense saved 2,588,649 bytes while preserving every byte on restore. All comparisons include the complete file, including audio, metadata, archive indexes and any embedded model. The installed programs are excluded.

For Papa's 20% challenge on this clip, the archive would have to fit in **13,311,600 bytes**. We still need to save **748,095 bytes** here. The [four-video result](README.md#how-we-measure-progress) is calculated separately.

## What it cost

| Mode | Pack and verify | Groups | SHA-256 of the archive |
| --- | ---: | ---: | --- |
| Dense | 433.71 s | 3 | `cebb01ff840ec474943048b525a076631c6659fe8defe36a05e0c06342b05819` |
| Quick | 182.64 s | 32 | `7e76534a88b275df23bf0f2821fc5b4eee9f8c65210b84d6717a50583e12eb6c` |

These are single measurements on an Apple Silicon Mac while other tests ran. Both include writing a temporary reconstruction. We checked the full output using `cmp` and SHA-256. We also extracted and checked the 7-Zip archive. One picture in Quick mode was skipped by the predictor. Its original data is still present and counted.

The commands below time a separate restore as well. Your timings will depend on the computer and its workload.

## Repeat the test

[Build both helpers](README.md#try-it-on-macos) and install the `7zz` command. Use the filename as supplied because 7-Zip stores its name in the archive. The original SHA-256 is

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
