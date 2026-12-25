<p align="center">
  <img src="DirectDrive.svg" alt="DirectDrive" width="530">
</p>

**Solo 12** is an experimental archiver for H.264 videos. Preview a video directly from its archive or restore the original MP4 byte for byte.

[Try it on a Mac](#try-it-on-macos) · [See the test video](200%20Years%20-%20Short.mp4) · [Read the case study](CASE-STUDY.md) · [Contribute](CONTRIBUTING.md)

## It started with a question

*Could I fit 1 GB into just a few bytes?*

I make videos for YouTube. When I finish an edit, I still want to keep the original footage. I might want a moment I cut out, or I might want to tell the story a different way. And if I only want to watch a few seconds, why should I have to find space for another copy of the entire video?

I learned that a tiny instruction can describe a lot of data. “Write a billion zeros” fits in one sentence. A billion bytes from a camera are a different puzzle. A short instruction only helps if we can find a pattern that really is there.

So I tried a smaller question. **Could I shrink one of my own videos and get every single byte back?**

## Papa's challenge

One of our early versions beat 7-Zip by **4.87%**. I was excited. Then I thought about Papa.

Even 80 or 90 marks don't always impress him. When we picked a goal of 20% smaller than 7-Zip, I wondered whether *that* would be enough to surprise him. So we kept studying.

By Solo 9 we had reached 13.45%. Solo 11 took us to 15.21%. Today, Solo 12 reaches **15.64%** on the same four videos.

![DirectDrive improved from 4.87% to 15.64% smaller than 7-Zip Ultra on four development videos. Papa’s challenge is 20%.](progress.svg)

We still haven't met Papa's expectation. I can tell you exactly how far away we are.

**5,520,041 bytes.**

Mummy suggested putting the project on GitHub so other people could help. That's why the code is here. I've also shared one of my own Shorts so you can check the result for yourself.

## A 12-second experiment you can repeat

My Short [**200 Years**](200%20Years%20-%20Short.mp4) is just over 12 seconds long. It contains 370 video frames, the sound, and a few things you would never notice by watching it. All of those bytes count.

| What I tried | Space saved from the original | What came back |
| --- | ---: | --- |
| 7-Zip Ultra | 8,844 bytes | Exact original |
| DirectDrive Quick | 1,865,475 bytes | Exact original |
| DirectDrive Dense | **2,555,569 bytes** | **Exact original** |

On this one Short, Dense was **15.35% smaller than the MP4** and **15.31% smaller than 7-Zip**. It took about 84 seconds to pack and verify on the test Mac. That's a lot of waiting for a 12-second video. Speed is one of the things I'd love help with.

[See the sizes, timings, file fingerprint and commands in the case study →](CASE-STUDY.md)

## How does it work?

Imagine a camera moving past a bookshelf. In the next frame, you might be able to guess where the edge of a book will be. H.264 already makes predictions like this. What interested us was whether we could also predict **the decisions the encoder made** when its guess was a little off.

DirectDrive reads those decisions from the compressed video. It looks at nearby edges, motion and the detail already decoded. When a decision is predictable, the archiver can often describe it with fewer bits. When the guess is wrong, the archive still records what actually happened.

The reader repeats those steps to reconstruct the original compressed bytes. Audio, metadata and other MP4 data are preserved too. There is no audio or video transcoding.

| I want to… | Use | What to expect |
| --- | --- | --- |
| Save the most space | **Dense** | Longer groups and potentially slower seeks |
| Jump around a video | **Quick** | Shorter groups and a larger archive |
| Watch without a full MP4 copy | **Preview** | A local browser player that decodes on demand |
| Check my archive | **Verify** | A full reconstruction check in memory |
| Edit in an app that needs an MP4 | **Restore** | A separate, verified MP4 on disk |

> [!WARNING]
> This is research software. Keep your originals, independent backups and the matching reader. Packing leaves the source in place, so keeping both copies uses more disk space. Only open trusted files. The archive is not encrypted.

## Try it on macOS

Start with the Short in this repository. No personal footage is needed.

**What you'll need.** We tested on an Apple Silicon Mac with Python 3.11 or newer, Apple Command Line Tools, and FFmpeg with `ffprobe` and `libx264`. The build also uses `curl`, `tar`, `make` and `shasum`. Use a local disk with hard-link support. Other platforms are unverified.

### 1. Build and test

Open Terminal and run these commands in a fresh checkout.

```sh
git clone https://github.com/AadyTime/DirectDrive.git
cd DirectDrive
curl -fL https://ffmpeg.org/releases/ffmpeg-8.0.1.tar.xz -o ffmpeg-8.0.1.tar.xz
sh build.sh
python3 -B -m unittest -v test_solo
```

The build checks the FFmpeg source checksum before unpacking. It modifies only the local build tree. The tests generate their own temporary videos and should end with `OK`. [More about the build and file format](BUILD.md).

### 2. Shrink the Short and prove it comes back

```sh
python3 solo.py dense "200 Years - Short.mp4" sample.dd12
python3 solo.py verify sample.dd12
python3 solo.py restore sample.dd12 restored.mp4
cmp "200 Years - Short.mp4" restored.mp4 && echo "Every byte matches."
```

If the last line prints **Every byte matches.**, the entire recovered MP4 is identical to the one you started with. Use a fresh output name for each run. DirectDrive refuses to overwrite an existing file.

### 3. Watch directly from the archive

```sh
python3 solo.py pack "200 Years - Short.mp4" quick.dd12
python3 solo.py preview quick.dd12
```

The `pack` command selects Quick mode. Keep Terminal open while the video plays. Press Control-C to stop the local server. Playback can stall while a group is decoded. For a Mac file picker, run `python3 launch.py`.

<details>
<summary>Which files work, and what if my video fails?</summary>

This reader targets progressive 8-bit 4:2:0 H.264 MP4s with CABAC, four-byte NAL lengths and one slice per sample. Not every MP4 qualifies. Large groups and unsupported streams can fail. DirectDrive also refuses to save an archive that would be as large as the input or larger.

If the built-in sample works but your file fails, keep your file and share the error and codec information in a [GitHub issue](https://github.com/AadyTime/DirectDrive/issues). Remove identifying paths and private details first. Keep older readers for older archive formats.

</details>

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

## Help us find the next byte

You don't have to write a video codec to help.

- **Make videos?** [Run the comparison](CASE-STUDY.md#repeat-the-test) on footage you own. Tell us when it fails, too. You can share the numbers without uploading the video.
- **New to the project?** [Tell us where you got stuck](https://github.com/AadyTime/DirectDrive/issues). A clearer first run helps everyone who comes after you.
- **Write code?** Try a faster seek, a smaller prediction model or a build on another platform. The [contributor guide](CONTRIBUTING.md) points to the code and the tests.

The first question was whether a gigabyte could fit into a few bytes. Now we have a much more interesting one. **Which byte can we save next, and how can we prove we can put it back?**

## License and sample media

The original DirectDrive code and documentation are available under the [GNU Lesser General Public License, version 2.1 or later](LICENSE) (SPDX `LGPL-2.1-or-later`). FFmpeg retains its [upstream notices](FFMPEG-LICENSE.md). The local FFmpeg modifications use LGPL 2.1 or later.

**The sample video `200 Years - Short.mp4` is excluded from the software license.** It is shared here for testing DirectDrive. The creator retains the rights to the video. Please ask before reusing the footage elsewhere.
