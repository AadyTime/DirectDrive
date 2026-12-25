# Building and understanding Solo 14

Start with the [tested macOS instructions](README.md#try-it-on-macos). The Python tools use the standard library. The system `ffprobe` inspects MP4 packet positions and codec configuration. The system `ffmpeg` with libx264 generates fixtures for unit tests. Building both helpers requires a separate, unmodified [FFmpeg 8.0.1 source archive](https://ffmpeg.org/releases/ffmpeg-8.0.1.tar.xz).

Run `sh build.sh` from the repository root with the archive in the same folder, or pass its path as the first argument. The build checks SHA-256 against `05ee0b03119b45c0bdb4df654b96802e909e0a752f72e4fe3794f487229e5a41`. It creates a new `build` directory, configures the H.264 decoder, runs `inject.py`, and statically links both helpers against the local libavcodec and libavutil. Use `sh link.sh` to regenerate probability tables and relink after editing `solo.c` (Quick) or `solo-dense.c` (Dense). Use a fresh working directory for a full rebuild.

See [FFmpeg's license notes](FFMPEG-LICENSE.md) and the individual upstream notices in the downloaded source. The local modifications to FFmpeg are available under LGPL 2.1 or later. The upstream notices refer to files in the FFmpeg tree. The LGPL 2.1 text is also included here as [LICENSE](LICENSE).

## Decoder changes

The injector changes three local files in libavcodec. It redirects CABAC operations in cabac_functions.h, obtains slice context in h264_slice.c and supplies block context, motion candidates and coefficient history from h264_cabac.c. No system FFmpeg installation is modified. The custom library uses single-threaded global state in one process per group. Do not substitute it into another FFmpeg application. Retain the original helper or a known compatible build for recovery. The bitstream depends on model details and matching parser behavior.

The helper reads one group from standard input. All integers in the framing are big-endian. For pack and unpack, 12,480 (Dense) or 37,696 (Quick) bytes of movie-specific quantized model weights precede the header. Training consumes a group without weights and returns these bytes. The common header is a 32-bit configuration length, the AVC configuration bytes and a 32-bit slice count. The raw representation has one 32-bit length plus escaped NAL per slice. The compact representation stores the unescaped length, one-byte header size, header bytes, coded length, range-coded data, one termination byte and two tail bytes. The byte-exact round trip is checked before a new archive is published. Use only trusted test files.

## Solo 14

The eight-byte signature is DDSOLO14 and the extension is .dd14. Keep this reader and both helpers together. Each group begins with independent state. Solo 14 estimates a block from previously decoded reference pixels or an intra prediction mode. For a completed supported block, a private inverse transform with an assumed flat quantization matrix improves the estimate for its neighbors. Edge disagreement informs both residual coding and the decision to signal a block. These are probability estimates. The reader recovers the original coded decisions including any differences from those estimates. The model does not change the decoded video or replace any MP4 bytes with estimated pixels.

For a block with one active motion reference and two available pictures, the predictor projects the decoded vector using relative picture order. Differences between this projection and the active prediction inform coefficient locations, magnitudes and signs.

## Reading partial data

`solo.py` splits a video at group starts and caps the group size at 256 pictures for Dense and 12 for Quick. Each archive has its own model starter, stored inside the compressed index, with a decoded size of 12,480 bytes for Dense or 37,696 bytes for Quick. Dense uses the `solo-dense` helper with its `lean` option. Both reader and writer must agree on the starter and model.

A read starts at the corresponding group boundary and can stop at a verified prefix checkpoint. The block cache lets later reads reuse decoded bytes. A seek near the end of a group may still require decoding the entire group. The local preview server handles byte-range requests using this same reader.

A full verification checks reconstructed groups and the movie digest. Checksums help detect accidental changes. Only use files from a trusted source.

## Collections

A collection (`DDSET014`) stores identical segments once across multiple Solo 14 archives. It preserves the original archive names. Use trusted files and keep backups. The movie benchmarks measure individual archives and exclude collection savings.

```sh
python3 collection.py create clips.ddset sample.dd14 quick.dd14
python3 collection.py list clips.ddset
python3 collection.py verify clips.ddset 0
python3 collection.py preview clips.ddset 0
python3 collection.py restore clips.ddset 0 first.mp4
```

The number selects a member starting at zero. Preview reads directly from the collection. Savings depend on exact matches. Two different edits of a scene can share very few identical segments.
