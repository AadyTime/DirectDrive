# Help us reach 20%

Our first rule is simple. Even one changed byte means the experiment failed.

## Pick a starting point

- **Test a different clip.** Try camera footage, screen recordings or animation you own. Report failures and files that grow as well as wins. The [case study](CASE-STUDY.md) gives the commands.
- **Improve compression.** In a 96-picture sample, signaling which coefficients were present and where they stopped used about 41% of the estimated picture coding cost. Look at `dd_sig` and `predict` in [solo-dense.c](solo-dense.c) and [solo.c](solo.c). Can the remaining unexplained edges help predict the next coefficient?
- **Make seeking faster.** Look at `Reader.read` and `Reader.block` in [solo.py](solo.py). Measure a cold read and a repeat read at the same byte offset. Count any extra index bytes.
- **Improve portability.** Report your compiler, operating system and CPU. Check that an archive built on one system restores exactly on another before claiming compatibility.

## Send a change

1. Fork the repository and make a branch. Follow the [build instructions](README.md#try-it-on-macos). After changing `solo.c` or `solo-dense.c`, run `sh link.sh`. For hook changes, build from a fresh checkout.
2. Run `python3 -B -m unittest -v test_solo`. The tests generate High and Main profile clips with silent AAC, metadata and extra trailing bytes. They check both modes, collection recovery, range reads, corrupt input and overwrite protection.
3. Run the [sample benchmark](CASE-STUDY.md) before and after. Include the exact byte totals and timings in your pull request. Use the same inputs, group sizes and baseline settings. Count every model, side file, table and index needed for recovery.
4. Explain what changed, what you expected and where it failed. If a change affects decoding, isolate it under a different format signature and extension. Existing `.dd14` archives must still decode with their original reader.

You can also open an issue with a small reproducible example. Please leave personal paths, private footage and identifying metadata out of public reports. The benchmark prints filenames and hashes, so review its output before posting. Do not include generated binaries, archives or local build folders in a pull request.
