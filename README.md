# FloatFlux (`.ffx`)

**English** | [简体中文](README.zh-CN.md)

[![Build](https://github.com/sliots/FloatFlux/actions/workflows/build.yml/badge.svg)](https://github.com/sliots/FloatFlux/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/sliots/FloatFlux?sort=semver)](https://github.com/sliots/FloatFlux/releases/latest)
[![License: MIT](https://img.shields.io/github/license/sliots/FloatFlux)](LICENSE)
[![Scoop](https://img.shields.io/badge/scoop-floatflux-blue)](#install)
![Language](https://img.shields.io/badge/language-C99-informational)
![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux-lightgrey)
![PCM](https://img.shields.io/badge/PCM-float32%20%7C%20int%208%2F16%2F24%2F32-brightgreen)
![foobar2000](https://img.shields.io/badge/foobar2000-input%20component-orange)
![vs WavPack](https://img.shields.io/badge/vs%20WavPack%20--hh-13%25%20smaller-success)

A lossless audio codec tuned for **32-bit floating-point PCM** that also handles 8/16/24/32-bit integer PCM.
It ships as a command-line tool (`ffx`), a foobar2000 input component (`foo_input_ffx`) and a C library (`floatflux.dll` / `libfloatflux`), and is meant to replace WavPack.

## Key features

**General**
- Lossless: the decoded file is **byte-for-byte identical** to the original WAV. That covers the header, LIST/bext and other chunks, and odd padding bytes.
- One command-line tool: `ffx` encode | `-d` decode | `-t` test | `-i` info | `-e` edit tags. The file extension is `.ffx`.
- Portable C99 core with no dependencies. MIT licensed.

**Supported input**
- RIFF WAVE, RF64 and WAVE_FORMAT_EXTENSIBLE.
- 8, 16, 24 and 32-bit integer PCM, plus 32-bit IEEE float.
- Up to 32 channels, any sample rate.
- NaN, ±Inf, denormals and -0.0 are all preserved exactly.

**Compression**
- 5 levels, `-0` to `-4`. The default is `-1`.
- Levels 3 and 4 only spend more time encoding: they try several predictor sets per frame. Decoding runs at level 2 speed.
- A cascade of backward-adaptive predictors: NLMS with stereo cross-terms, then long sign-LMS stages.
- Residuals use adaptive Golomb coding. The most important bits go through a context-modelled binary range coder.
- Float input is split into an integer part and raw mantissa bits. Float files made from integer sources therefore compress to about the size of the integer original.

**Speed**
- Multithreaded encoding and decoding, because frames are independent. `-j N` picks the thread count.
- SIMD: NEON on ARM. On x86 the AVX2 path is picked at run time, with SSE2 as the fallback.
- Integer arithmetic only. All paths (AVX2, SSE2, NEON, scalar) produce bit-identical output.

**Reliability**
- CRC32 on every frame and an MD5 over the whole stream.
- **Damaged files still decode.** Frames that are lost or corrupt are replaced with silence of the same length, so the output keeps its full length, and every damaged range is listed by time ([details](#damaged-files)).
- `-t` verifies a file without writing anything. `-v` decodes each frame right after encoding it and compares the result.
- Fuzz-tested under ASan and UBSan: corrupt input never crashes the decoder.

**Tags**
- APEv2 tags and pictures (front cover, back cover, …) are stored after the audio. Editing them rewrites only the tag and never touches the audio.
- On encode, tags in the WAV's LIST/INFO chunk are imported. You can also set tags with `--tag` and `--picture`.
- `-i` shows the audio layout, size, encoder version and level, seek table state, tags and pictures.

**Ease of use**
- UTF-8 file names and arguments on every platform, including Windows.
- Reads WAV from stdin and decodes to stdout (`-`), so it works as a foobar2000 converter target.
- foobar2000 component: playback, sample-accurate seeking, tag and album art editing, and playback through damaged files.
- Library API for other programs: a streaming encoder and decoder, damage-tolerant decoding, and tags.

## Install

- **Scoop (Windows):**
  ```
  scoop bucket add floatflux https://github.com/sliots/FloatFlux
  scoop install floatflux
  ```
- **Releases:** [download](https://github.com/sliots/FloatFlux/releases/latest) any of the following:
  - `ffx` for Windows (x64/x86), Linux x86-64 (static) or macOS arm64;
  - the foobar2000 component `foo_input_ffx-<version>.fb2k-component`;
  - the library (`sdk/`: DLL or shared object, import library, `ffx.h`).
- **foobar2000:** go to Preferences → Components → Install… and pick the `.fb2k-component` file.

## Benchmark

Test machine: Apple M1 (8 cores), WavPack 5.9.0. Each time is the total for the whole set, including file I/O.

**Dataset:** 8 files · 277 MiB · float32 music, premix and voice; 16-bit sources converted to float; resampled "true float" material with gain; 24-bit/96 kHz integer and its float version; 16-bit integer.

| Encoder | Threads | Size | Encode | Decode |
|---|---|---:|---:|---:|
| **ffx -0** | all | **44.49%** | 1.51 s | 1.36 s |
| **ffx -1 (default)** | all | **42.84%** | 1.74 s | 1.49 s |
| ffx -2 | all | 42.54% | 2.47 s | 1.96 s |
| ffx -3 | all | 42.18% | 6.27 s | 2.07 s |
| WavPack -f | all | 53.22% | 1.06 s | 0.79 s |
| WavPack (default) | all | 50.85% | 1.41 s | 0.99 s |
| WavPack -h | all | 50.17% | 2.08 s | 1.31 s |
| WavPack -hh | all | 49.49% | 2.73 s | 1.56 s |
| WavPack -hhx3 | all | 47.86% | 10.73 s | 1.58 s |
| ffx -1 | 1 | 42.84% | 6.64 s | 6.12 s |
| WavPack -hh | 1 | 49.49% | 7.22 s | 4.82 s |
| WavPack (default) | 1 | 50.85% | 3.88 s | 3.07 s |

Size of each file, as a percentage of the original WAV:

| File | WavPack | WavPack -hh | WavPack -hhx3 | ffx -0 | ffx -1 | ffx -3 |
|---|---:|---:|---:|---:|---:|---:|
| music_f32 | 55.67% | 55.17% | 50.89% | 47.90% | 47.19% | 47.01% |
| premix_f32 | 57.35% | 56.73% | 55.23% | 54.82% | 54.04% | 53.12% |
| song_dsp_f32 (true float) | 68.72% | 67.15% | 66.93% | 67.27% | 66.51% | 66.03% |
| song_i16 | 55.51% | 52.00% | 51.05% | 51.58% | 50.39% | 49.41% |
| song_i16asf32 | 27.76% | 26.01% | 25.53% | 25.80% | 25.20% | 24.71% |
| song_i24_96k | 55.92% | 54.28% | 52.05% | 43.68% | 40.32% | 39.33% |
| song_i24asf32_96k | 41.95% | 40.71% | 39.04% | 32.77% | 30.25% | 29.50% |
| voice_f32 | 57.30% | 56.31% | 56.09% | 54.76% | 53.91% | 53.75% |

- The default level, `-1`, is smaller than WavPack's strongest mode (`-hhx3`) on every file.
- Overall, `-1` is about 13% smaller than `-hh`.
- With multiple threads, `ffx` encodes and decodes as fast as `-hh` or faster.
- On a single thread, decoding runs at about 0.8× the speed of `-hh`. That is still over 100× realtime, so it is not a bottleneck for playback.

To reproduce on your own library, run `tools/bench_vs_wavpack.sh <wav-dir> ./ffx`.

`tools/simd_bench.py` compares the SIMD paths. On GitHub's x86-64 runners, on a synthetic 30 s stereo float clip, AVX2 is about 5–10% faster than SSE2 at `-2`. At `-0` and `-1` the two are about the same, because most of the time goes to the 64-bit NLMS stages and the entropy coder, not the long LMS filters.

## Command line

```
ffx [options] file.wav ...        encode to file.ffx
ffx -d [options] file.ffx ...     decode to file.wav
ffx -t file.ffx ...               verify integrity (CRC + MD5)
ffx -i file.ffx ...               show stream info and tags
ffx -e [tag options] file.ffx ... edit tags in place

-0 .. -4   level: 0 fast, 1 normal (default), 2 high, 3 extra (slow encode), 4 insane (very slow encode)
-o PATH    output file (single input only; with -d, '-' means stdout)
-j N       threads (default: all cores)
-v         verify every frame after encoding
-y         overwrite existing output
-q         quiet

tags (encode and -e; APEv2, applied in order):
--tag KEY=VALUE         set a text tag (an empty value removes it)
--picture FILE          set the front cover ("Cover Art (Front)")
--picture KEY=FILE      set another picture, e.g. "Cover Art (Back)=back.jpg"
--remove-tag KEY        remove a tag or picture
--clear-tags            remove all tags and pictures
--no-wav-tags           do not import the WAV's LIST/INFO tags
```

An input of `-` reads from stdin and requires `-o`. Example output of `ffx -i`:

```
song.ffx
  Audio       : 32-bit float, 2 ch, 48000 Hz
  Duration    : 1:30.027 (4321280 samples)
  Size        : 15.54 MiB, 47.19% of WAV, 1450 kbps
  Encoder     : FloatFlux 1.0.0, level 1 (normal)
  Frames      : 17 x 262144 samples (5.46 s), seek table OK
  MD5         : 94f6d405eb9bd744a8c8d695e48aaba5
  Tags (APEv2):
    Title             : Song
    Artist            : Someone
    Cover Art (Front) : cover.jpg, JPEG, 182.4 KiB
```

## Damaged files

`ffx -d` and `ffx -t` do not stop at the first error:

```
song.ffx: DAMAGED  1 range, 5.461 s replaced with silence
  0:16.384 - 0:21.845  (5.461 s, samples 786432-1048575)
song.ffx -> song.wav  written with damaged parts replaced by silence
```

- **Where frames are found.** Frame positions come from the CRC-protected seek table, so damage to one frame never shifts the frames after it. If a frame header is damaged but its audio is intact, the frame is rebuilt from the seek table and decodes normally.
- **Without a seek table** (piped input, or a damaged table), the decoder looks for the next frame whose CRC is correct and carries on from there.
- **Truncated files** are padded with silence to their full length.
- **Exit status:**
  - `-d` returns 0 only if the output is bit-exact (MD5 verified).
  - `-t` returns 1 for any damage, including a damaged seek table or a repaired frame header.
- **The decoded file is kept** even when the file is damaged.
- **In foobar2000,** damaged files play through, and every concealed spot is logged to the console. *File Integrity Verifier* still reports them as errors.

## foobar2000

**Playback:** after installing the component you can play `.ffx` files, seek in them, and edit their tags and album art (APEv2). Float sources are passed through as 32-bit float with no loss of precision. Properties show the encoder version and compression level.

**Converting (encoding):** go to Converter → Output format → Add New and fill in:

| Field | Value |
|---|---|
| Encoder | full path to `ffx.exe` |
| Extension | `ffx` |
| Parameters | `-q -y -1 - -o %d` |
| Format is | Lossless |
| Highest BPS mode supported | 32 |

To keep float data, set the output bit depth to 32-bit float in the converter settings. foobar2000 writes the tags itself through this component once encoding finishes.

## Library

`core/ffx.h` is the whole API. You can link the static library (CMake target `floatflux_static`) or use the shared one: `floatflux.dll` (define `FFX_SHARED`), `libfloatflux.so` or `libfloatflux.dylib` (`make lib`). It provides:

- `ffx_encoder_open / write / finish`: writes a complete `.ffx` from interleaved samples. Without a source WAV header, a canonical one is generated.
- `ffx_decoder_open / read / seek`: sample-accurate seeking. `ffx_decoder_set_conceal(d, 1)` turns on damage concealment, and `ffx_decoder_damage()` reports what was concealed.
- `ffx_decoder_read_frame` + `ffx_decode_frame`: raw frame access for parallel decoding, as used by `ffx`.
- `ffx_tags_*` and `ffx_file_read_tags / ffx_file_write_tags`: APEv2 tags and pictures, edited in place. Paths are UTF-8.
- Free memory the library returns with `ffx_free()`.

`tests/api_test.c` is a complete example.

## Build

macOS / Linux:

```sh
make            # ./ffx
make lib        # libfloatflux.so / libfloatflux.dylib
make test       # round-trip, seek, damage, tag and API tests
```

Windows (CLI and DLL):

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
```

foobar2000 component (Visual Studio 2022+, v143 toolset):

1. Download the [foobar2000 SDK](https://www.foobar2000.org/SDK) and extract it to `sdk\` in the repository root. You should get `sdk\foobar2000\` and `sdk\pfc\`. To use a different location, set the MSBuild property `FB2K_SDK`.
2. Open `foo_input_ffx\foo_input_ffx.sln` and build Release for x86 or x64.
3. The output is `foo_input_ffx\bin\<platform>\Release\foo_input_ffx.dll`.
4. To package the component:
   - Put the x86 DLL at the root of a zip.
   - Put the x64 DLL in an `x64\` subfolder.
   - Rename the zip to `.fb2k-component`.

**Releases are automatic.** Bump `FFX_VERSION_MAJOR/MINOR/PATCH` in `core/ffx.h` and push to `main`. After the tests pass on Linux, macOS and Windows, [GitHub Actions](.github/workflows/build.yml):
- publishes release `v<version>` with every binary and `SHA256SUMS.txt`;
- updates the Scoop manifest `bucket/floatflux.json`.

## How it works

1. **Float → integer.**
   - Audio is split into blocks of 4096 frames.
   - The largest exponent in a block sets a power-of-two grid. Each sample is truncated to that grid, which gives its integer part X.
   - Mantissa bits below the grid are stored raw as "extra bits". For integer-sourced float they are all zero and are skipped.
   - NaN, Inf, denormals and -0.0 are stored as individual exceptions.
   - Low bits that are zero across a whole block ("wasted bits") are removed.
2. **Prediction cascade.** Every stage depends only on its own history, so the encoder and decoder run exactly the same code:
   1. first-order difference
   2. 1–2 stages of 64-bit fixed-point normalized LMS, with stereo cross-terms
   3. 0–3 stages of long int16 sign-LMS (AVX2/SSE2/NEON)
   4. a 2-tap sign-LMS correction
3. **Entropy coding.**
   - The Golomb parameter adapts to the signal.
   - The quotient (unary part) and the top remainder bit go through an adaptive binary range coder with context modelling.
   - The remaining bits are written raw.

## File format

```
header    80-byte fixed header + the bytes before the PCM data in the original file (head wrapper)
frames    "FXFR" u32 payload size, u32 sample frames, u32 CRC32(payload), payload   (repeated)
seek      "FXSK" u32 count, u64 frame offsets[count], u32 CRC32
trailer   the bytes after the PCM data in the original file (tail wrapper)
[tags]    optional APEv2
```

The fixed header (little-endian) holds:
- `"FFLX"`, version, flags
- sample type, bit depth, channels, sample rate
- total sample frames, frame length, channel mask
- MD5, seek table offset, trailer offset and length
- head length
- encoder level and version
- CRC32

See the comment at the top of `core/ffx_format.c` for details.

The default frame is about 5.5 s (262144 frames at 48 kHz). A seek decodes at most one frame.

## Limitations

- **Input formats:**
  - No 64-bit float PCM. WavPack does not support it either.
  - Input must be WAV or RF64. W64, AIFF and CAF are not supported.
- **No hybrid or lossy mode.**
- **32-bit integer PCM in foobar2000** is handled as float internally, the same as with every other decoder. Decoding with the CLI is always bit-exact.
- **Decoder cost:** the decoder does the same amount of work as the encoder, because the design is backward-adaptive. Single-threaded decoding is therefore slower than in forward-adaptive codecs such as FLAC.
- **Locating damage without a seek table:** if a frame header is damaged and the seek table cannot be used (for example, piped input), the position of the next intact frame is estimated from its byte offset. When frame sizes vary a lot, the concealed range may be off by a frame.

## Layout

```
core/            codec library (C99, no dependencies)
cli/             ffx command-line tool
foo_input_ffx/   foobar2000 input component
tests/           round-trip / damage / tag tests (run_tests.py), seek_test.c, api_test.c
tools/           benchmarks, Scoop manifest generator
bucket/          Scoop manifest (written by the release workflow)
```

## License

[MIT](LICENSE)
