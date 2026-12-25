# DirectDrive · Solo 12

**Can we make an already compressed video smaller and still get every byte back?**

I started with a much bigger question. Could I store 1 GB in just a few bytes? Then I looked at the videos I make for YouTube. I keep my original footage, I edit it, and the files pile up. I wanted to open a video straight from an archive without making room for another full copy.

I learned why a few bytes can describe a simple pattern but can't describe every possible 1 GB file. So I picked one problem I could actually measure. How much space could I save on the MP4s I already had, while keeping the video, sound, metadata and every other byte exactly the same?

## Papa's challenge

When I got to **4.87% smaller than 7-Zip**, I wanted to keep going. Papa has high expectations. Even 80 or 90 marks don't impress him easily. I wondered if 20% would be enough to surprise him.

| On the same four development videos | Smaller than 7-Zip Ultra |
| --- | ---: |
| Solo 3 | 4.87% |
| Solo 9 | 13.45% |
| Solo 11 | 15.21% |
| **Solo 12 Dense** | **15.64%** |
| **Papa's challenge** | **20.00%** |

**We haven't met Papa's expectation yet.** We're 5,520,041 bytes away. Mummy suggested putting the code on GitHub so other people could help. If you can save even a few more bytes, I want to see how you did it.

[Read the 200 Years case study](CASE-STUDY.md) · [Get the original test video](200%20Years%20-%20Short.mp4) · [Help us reach 20%](CONTRIBUTING.md)

## What works today

DirectDrive Solo 12 is an experimental archiver for a subset of H.264 MP4s. It models decisions already in the compressed picture stream, including motion and the detail left over after prediction. It stores enough information to recover the original decisions even when its predictions are wrong. Audio and the other MP4 bytes travel alongside the picture records. There is no video or audio transcoding.

- **Dense** favors smaller files. **Quick** uses shorter groups to limit how much data a seek may need to decode.
- **Preview** serves the reconstructed MP4 to a browser on this computer. You can also request a byte range. Seeking can be slow. Editors that expect an MP4 may require a full restore.
- **Verify** reconstructs and checks the file without writing another full MP4 to disk.

> [!WARNING]
> Use trusted inputs and keep your original files, independent backups and the matching reader. This is research software. The packer keeps the source file, so keeping both copies uses more disk space. The archive is not encrypted. Avoid opening untrusted archives.

## Try it on macOS

Tested on Apple Silicon. Use Python 3.11 or newer, Apple Command Line Tools, and an installed FFmpeg with `ffprobe` and `libx264` for testing. You also need `curl`, `tar`, `make`, `shasum` and a disk that supports hard links. Use a fresh checkout.

```sh
git clone https://github.com/AadyTime/DirectDrive.git
cd DirectDrive
curl -fL https://ffmpeg.org/releases/ffmpeg-8.0.1.tar.xz -o ffmpeg-8.0.1.tar.xz
sh build.sh
python3 -B -m unittest -v test_solo
```

The build checks the FFmpeg source checksum before unpacking and modifies only the local build tree. [Build and format notes](BUILD.md) describe the decoder hooks.

```sh
python3 solo.py dense "200 Years - Short.mp4" sample.dd12
python3 solo.py verify sample.dd12
python3 solo.py restore sample.dd12 restored.mp4
cmp "200 Years - Short.mp4" restored.mp4
```

A successful `cmp` exits silently. Use `pack` instead of `dense` with a fresh output path for Quick mode. Preview with `python3 solo.py preview sample.dd12` and stop it with Control-C. The optional Mac file picker runs with `python3 launch.py`.

The current reader targets progressive 8-bit 4:2:0 H.264 with CABAC, four-byte NAL lengths and one slice per sample. Unsupported streams, large groups or archives that would expand can fail. Keep older readers for older archive versions.

## How we measure progress

| Four videos combined | Bytes | Saving vs. 7-Zip |
| --- | ---: | ---: |
| Original MP4s | 126,829,334 | — |
| 7-Zip Ultra | 126,738,080 | — |
| Solo 12 Quick | 112,690,811 | 11.08% |
| Solo 12 Dense | 106,910,505 | 15.64% |
| 20% target | 101,390,464 | 20.00% |

Dense saved **15.71% compared with the originals**. All eight complete restores passed byte comparison and SHA-256. Each file had its own archive, including all model and index bytes. The score compares sums of file sizes. Software installation sizes are excluded on both sides.

These are development results on four videos used to tune the model. A separate 30-second clip saved **7.90%** against 7-Zip in Dense mode. Your results will vary. One of the four development files is available here so you can [repeat that test](CASE-STUDY.md). The other three are private.

## License and sample media

The original DirectDrive code and documentation are available under the [GNU Lesser General Public License, version 2.1 or later](LICENSE) (SPDX `LGPL-2.1-or-later`). FFmpeg retains its [upstream notices](FFMPEG-LICENSE.md). The local FFmpeg modifications use LGPL 2.1 or later.

**The sample video `200 Years - Short.mp4` is excluded from the software license.** It is shared here for testing DirectDrive. The creator retains the rights to the video. Please ask before reusing the footage elsewhere.
