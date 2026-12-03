# FloatFlux (`.ffx`)

[English](README.md) | **简体中文**

[![Build](https://github.com/sliots/FloatFlux/actions/workflows/build.yml/badge.svg)](https://github.com/sliots/FloatFlux/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/sliots/FloatFlux?sort=semver)](https://github.com/sliots/FloatFlux/releases/latest)
[![License: MIT](https://img.shields.io/github/license/sliots/FloatFlux)](LICENSE)
[![Scoop](https://img.shields.io/badge/scoop-floatflux-blue)](#安装)
![Language](https://img.shields.io/badge/language-C99-informational)
![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux-lightgrey)
![PCM](https://img.shields.io/badge/PCM-float32%20%7C%20int%208%2F16%2F24%2F32-brightgreen)
![foobar2000](https://img.shields.io/badge/foobar2000-input%20component-orange)
![vs WavPack](https://img.shields.io/badge/vs%20WavPack%20--hh-13%25%20smaller-success)

FloatFlux 是一个无损音频编解码器，针对 **32 位浮点 PCM** 优化，也支持 8/16/24/32 位整数 PCM。
它以三种形式提供：命令行工具 `ffx`、foobar2000 输入组件 `foo_input_ffx`，以及 C 库（`floatflux.dll` / `libfloatflux`）。目标是替代 WavPack。

## 主要特性

**通用**
- 无损：解码结果与原 WAV **逐字节一致**，WAV 头、LIST/bext 等附加块、奇数填充字节都会保留。
- 一个命令行工具完成所有操作：`ffx` 编码 | `-d` 解码 | `-t` 校验 | `-i` 查看信息 | `-e` 编辑标签。扩展名 `.ffx`。
- 核心为 C99，无第三方依赖，MIT 许可证。

**支持的输入**
- 容器：RIFF WAVE、RF64、WAVE_FORMAT_EXTENSIBLE。
- 采样格式：8/16/24/32 位整数 PCM，32 位 IEEE 浮点。
- 最多 32 声道，采样率不限。
- NaN、±Inf、非规格化数、-0.0 都能无损保留。

**压缩**
- 5 个级别（`-0` 到 `-4`），默认 `-1`。
- 级别 3/4 只是在编码时为每帧多试几组预测器参数，解码速度与级别 2 相同。
- 预测部分是一串后向自适应预测器：先是带立体声交叉项的 NLMS，再接长阶符号 LMS。
- 残差用自适应 Golomb 编码，最关键的几位交给带上下文建模的二进制区间编码器。
- 浮点样本拆成整数部分和尾数位分别编码，因此由整数音源转成的浮点文件，压缩后与原整数文件大小几乎相同。

**速度**
- 帧与帧相互独立，编码和解码都能多线程并行（`-j N`）。
- SIMD：ARM 上用 NEON；x86 上运行时检测 CPU，支持 AVX2 就用 AVX2，否则用 SSE2。
- 只用整数运算。AVX2、SSE2、NEON 和纯标量实现的输出逐位一致。

**可靠性**
- 每帧有 CRC32，整个数据流有 MD5。
- **损坏的文件也能解码**：丢失或损坏的帧用等长的静音替代，输出始终保持原长度，并逐段列出损坏的时间范围（[详见下文](#损坏文件的处理)）。
- `-t` 只校验、不输出文件；`-v` 在编码完成后逐帧解码，并与原始数据比对。
- 经过 ASan/UBSan 模糊测试，遇到损坏的输入解码器不会崩溃。

**标签**
- APEv2 标签和图片（正面封面、背面封面等）存放在音频数据之后。修改标签只重写标签本身，不会动到音频数据。
- 编码时会自动导入 WAV 文件 LIST/INFO 块中的标签，也可以用 `--tag`、`--picture` 指定。
- `-i` 会显示声道布局、文件大小、编码器版本和压缩级别、寻址表状态、标签和图片。

**易用性**
- 所有平台（包括 Windows）都支持 UTF-8 文件名和参数。
- 支持从 stdin 读入、解码到 stdout（用 `-` 表示），可以直接作为 foobar2000 转换器的编码器。
- foobar2000 组件：播放、采样级精确寻址、编辑标签和封面；遇到损坏的文件也能继续播放。
- 提供库 API 供其他程序调用：流式编码器和解码器、损坏容错解码、标签读写。

## 安装

- **Scoop（Windows）**：
  ```
  scoop bucket add floatflux https://github.com/sliots/FloatFlux
  scoop install floatflux
  ```
- **Releases**：在 [Releases 页面](https://github.com/sliots/FloatFlux/releases/latest) 可以下载以下文件：
  - `ffx` 命令行工具：Windows（x64/x86）、Linux x86-64（静态链接）、macOS arm64；
  - foobar2000 组件 `foo_input_ffx-<版本>.fb2k-component`；
  - 库文件，在压缩包的 `sdk/` 目录中，包括 DLL 或共享库、导入库和 `ffx.h`。
- **foobar2000**：Preferences → Components → Install… 选择 `.fb2k-component` 文件。

## 测试结果

测试环境：Apple M1（8 核），对比 WavPack 5.9.0。表中时间是整批文件的总耗时，包括读写文件。

**测试语料：** 共 8 个文件、277 MiB，包括：
- float32 的音乐、混音和人声；
- 由 16 位音源转成的 float；
- 经过重采样和增益处理、真正用到浮点精度的 float；
- 24 位/96 kHz 整数文件及其 float 版本；
- 16 位整数文件。

| 编码器 | 线程 | 体积 | 编码 | 解码 |
|---|---|---:|---:|---:|
| **ffx -0** | 全部 | **44.49%** | 1.51 s | 1.36 s |
| **ffx -1（默认）** | 全部 | **42.84%** | 1.74 s | 1.49 s |
| ffx -2 | 全部 | 42.54% | 2.47 s | 1.96 s |
| ffx -3 | 全部 | 42.18% | 6.27 s | 2.07 s |
| WavPack -f | 全部 | 53.22% | 1.06 s | 0.79 s |
| WavPack（默认） | 全部 | 50.85% | 1.41 s | 0.99 s |
| WavPack -h | 全部 | 50.17% | 2.08 s | 1.31 s |
| WavPack -hh | 全部 | 49.49% | 2.73 s | 1.56 s |
| WavPack -hhx3 | 全部 | 47.86% | 10.73 s | 1.58 s |
| ffx -1 | 1 | 42.84% | 6.64 s | 6.12 s |
| WavPack -hh | 1 | 49.49% | 7.22 s | 4.82 s |
| WavPack（默认） | 1 | 50.85% | 3.88 s | 3.07 s |

各文件压缩后体积（占原 WAV 的百分比）：

| 文件 | WavPack | WavPack -hh | WavPack -hhx3 | ffx -0 | ffx -1 | ffx -3 |
|---|---:|---:|---:|---:|---:|---:|
| music_f32 | 55.67% | 55.17% | 50.89% | 47.90% | 47.19% | 47.01% |
| premix_f32 | 57.35% | 56.73% | 55.23% | 54.82% | 54.04% | 53.12% |
| song_dsp_f32（真浮点） | 68.72% | 67.15% | 66.93% | 67.27% | 66.51% | 66.03% |
| song_i16 | 55.51% | 52.00% | 51.05% | 51.58% | 50.39% | 49.41% |
| song_i16asf32 | 27.76% | 26.01% | 25.53% | 25.80% | 25.20% | 24.71% |
| song_i24_96k | 55.92% | 54.28% | 52.05% | 43.68% | 40.32% | 39.33% |
| song_i24asf32_96k | 41.95% | 40.71% | 39.04% | 32.77% | 30.25% | 29.50% |
| voice_f32 | 57.30% | 56.31% | 56.09% | 54.76% | 53.91% | 53.75% |

结论：
- 默认级别 `-1` 在每个文件上都比 WavPack 最强的 `-hhx3` 更小，总体积比 `-hh` 小约 13%。
- 多线程时，编码和解码耗时与 `-hh` 相当或更快。
- 单线程解码速度约为 `-hh` 的 0.8 倍。播放时仍有实时的 100 倍以上，不会成为瓶颈。

想在自己的音乐库上复现：`tools/bench_vs_wavpack.sh <wav目录> ./ffx`

`tools/simd_bench.py` 用来对比不同 SIMD 路径的速度。在 GitHub 的 x86-64 机器上，用一段合成的 30 秒立体声 float 测试：
- `-2` 时，AVX2 比 SSE2 快约 5–10%；
- `-0`/`-1` 时两者基本持平，因为耗时主要花在 64 位 NLMS 和熵编码上，而不是长阶 LMS。

## 命令行

```
ffx [选项] file.wav ...         编码为 file.ffx
ffx -d [选项] file.ffx ...      解码为 file.wav
ffx -t file.ffx ...             完整性校验（CRC + MD5）
ffx -i file.ffx ...             显示信息和标签
ffx -e [标签选项] file.ffx ...  原地编辑标签

-0 .. -4   压缩级别：0 快速，1 普通（默认），2 高，3 极高（编码慢），4 疯狂（编码很慢）
-o PATH    输出文件（仅单个输入；与 -d 一起用时 '-' 表示 stdout）
-j N       线程数（默认全部核心）
-v         编码后逐帧解码比对
-y         覆盖已存在的输出文件
-q         安静模式

标签选项（编码和 -e 均可用；APEv2，按顺序执行）：
--tag KEY=VALUE         设置文本标签（值为空表示删除）
--picture FILE          设置正面封面（"Cover Art (Front)"）
--picture KEY=FILE      设置其他图片，如 "Cover Art (Back)=back.jpg"
--remove-tag KEY        删除某个标签或图片
--clear-tags            删除全部标签和图片
--no-wav-tags           不导入 WAV 的 LIST/INFO 标签
```

输入写 `-` 表示从 stdin 读取，此时必须用 `-o` 指定输出。`ffx -i` 的输出示例：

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

## 损坏文件的处理

`ffx -d` 和 `ffx -t` 遇到错误不会立即停下：

```
song.ffx: DAMAGED  1 range, 5.461 s replaced with silence
  0:16.384 - 0:21.845  (5.461 s, samples 786432-1048575)
song.ffx -> song.wav  written with damaged parts replaced by silence
```

- **帧定位**：帧的位置取自带 CRC 保护的寻址表，一帧损坏不会让后面的帧错位。如果只是帧头损坏、音频数据完好，会根据寻址表重建帧头，照常解码。
- **没有可用的寻址表时**（例如从管道读入，或寻址表本身损坏），会向后搜索下一个 CRC 正确的帧，从那里继续解码。
- **截断的文件**：缺失的部分用静音补齐到原长度。
- **退出码**：
  - `-d`：仅当输出逐位正确（MD5 校验通过）时返回 0。
  - `-t`：只要发现任何损坏就返回 1，包括寻址表损坏和帧头被修复的情况。
- **解码出的文件始终保留**，即使源文件有损坏。
- **foobar2000**：播放时遇到损坏会继续播放，并把每处静音替代记录到控制台；但 *File Integrity Verifier* 仍会把它报告为错误。

## 在 foobar2000 中使用

**播放**：装好组件后，可以播放 `.ffx` 文件，支持寻址，也可以编辑标签和封面（APEv2）。浮点音源以 32 位浮点原样输出，没有精度损失。属性窗口会显示编码器版本和压缩级别。

**转换（编码）**：在 Converter → Output format → Add New 中按下表填写：

| 项目 | 值 |
|---|---|
| Encoder | `ffx.exe` 的完整路径 |
| Extension | `ffx` |
| Parameters | `-q -y -1 - -o %d` |
| Format is | Lossless |
| Highest BPS mode supported | 32 |

如果要保留浮点精度，需要在转换器的输出设置里把位深设为 32 位浮点。标签由 foobar2000 在编码完成后通过本组件写入。

## 库

全部 API 都在 `core/ffx.h` 里。可以链接静态库（CMake 目标 `floatflux_static`），也可以使用共享库：Windows 上是 `floatflux.dll`（需定义 `FFX_SHARED`），Linux/macOS 上是 `libfloatflux.so`/`.dylib`（用 `make lib` 生成）。主要接口：

- `ffx_encoder_open / write / finish`：把交错排列的样本写成完整的 `.ffx` 文件；没有原始 WAV 头时会自动生成一个标准 WAV 头。
- `ffx_decoder_open / read / seek`：解码，支持采样级精确寻址。`ffx_decoder_set_conceal(d, 1)` 开启损坏容错，`ffx_decoder_damage()` 查询被静音替代的部分。
- `ffx_decoder_read_frame` + `ffx_decode_frame`：逐帧读取原始数据，用于并行解码（`ffx` 命令行就是这样做的）。
- `ffx_tags_*`、`ffx_file_read_tags / ffx_file_write_tags`：读写 APEv2 标签和图片，原地修改；路径使用 UTF-8。
- 库返回的内存请用 `ffx_free()` 释放。

完整示例见 `tests/api_test.c`。

## 构建

macOS / Linux：

```sh
make            # 生成 ./ffx
make lib        # libfloatflux.so / libfloatflux.dylib
make test       # 往返、寻址、损坏、标签、API 测试
```

Windows（CLI 和 DLL）：

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
```

foobar2000 组件（Visual Studio 2022 及以上，v143 工具集）：

1. 下载 [foobar2000 SDK](https://www.foobar2000.org/SDK)，解压到仓库根目录的 `sdk\`，应能看到 `sdk\foobar2000\` 和 `sdk\pfc\` 两个目录。SDK 放在别处时，用 MSBuild 属性 `FB2K_SDK` 指定路径。
2. 打开 `foo_input_ffx\foo_input_ffx.sln`，选择 Release | x86 或 x64 编译。
3. 生成的 DLL 在 `foo_input_ffx\bin\<平台>\Release\foo_input_ffx.dll`。
4. 打包：建一个 zip，x86 版 DLL 放在根目录，x64 版放在 `x64\` 子目录，再把扩展名改成 `.fb2k-component`。

**自动发布**：修改 `core/ffx.h` 中的 `FFX_VERSION_MAJOR/MINOR/PATCH` 后推送到 `main`。Linux、macOS、Windows 上的测试全部通过后，[GitHub Actions](.github/workflows/build.yml) 会：
- 创建 `v<版本>` release，附带所有二进制文件和 `SHA256SUMS.txt`；
- 更新 Scoop 清单 `bucket/floatflux.json`。

## 算法概要

1. **浮点 → 整数**：
   - 每 4096 帧为一个块，按块内最大指数确定一个 2 的幂网格，把样本截断到这个网格上，得到整数部分 X。
   - 网格以下的尾数位作为 "extra bits" 原样存储。由整数音源转成的浮点文件，这部分全是零，会被自动省略。
   - NaN/Inf/非规格化数/-0.0 作为例外样本逐个原样保存。
   - 块内所有样本共同为零的低位（wasted bits）会被去掉。
2. **预测级联**：每一级只依赖自己的历史数据，编码端和解码端执行完全相同的计算。依次为：
   1. 一阶差分；
   2. 1–2 级 64 位定点归一化 LMS（含立体声交叉项）；
   3. 0–3 级长阶 int16 符号 LMS（AVX2/SSE2/NEON 加速）；
   4. 最后用一个 2 阶符号 LMS 做修正。
3. **熵编码**：
   - Golomb 参数随信号自适应调整。
   - 商（一元码部分）和余数的最高位用带上下文的自适应二进制区间编码。
   - 其余的位原样输出。

## 文件格式

```
文件头   80 字节固定头 + 原始文件中 PCM 数据之前的字节（head wrapper）
帧       "FXFR" u32 载荷长度, u32 采样帧数, u32 CRC32(载荷), 载荷   （重复）
寻址表   "FXSK" u32 数量, u64 帧偏移[数量], u32 CRC32
尾部     原始文件中 PCM 数据之后的字节（tail wrapper）
[标签]   可选 APEv2
```

固定头为小端序，依次包含：
- 标识 `"FFLX"`、版本、标志；
- 样本类型、位深、声道数、采样率；
- 总采样帧数、帧长、声道掩码；
- MD5；
- 寻址表偏移；
- 尾部偏移和长度；
- 头部长度；
- 编码级别和编码器版本；
- CRC32。

详见 `core/ffx_format.c` 顶部注释。

默认帧长约 5.5 秒（48 kHz 时为 262144 帧），一次寻址最多只需解码一帧。

## 已知限制

- **输入格式**：
  - 不支持 64 位浮点 PCM，WavPack 同样不支持。
  - 只接受 WAV/RF64，不支持 W64、AIFF、CAF。
- **编码模式**：没有混合（hybrid）或有损模式。
- **foobar2000 中的 32 位整数 PCM**：按 foobar2000 内部的 float 处理，所有解码器都是如此。用 CLI 解码则始终逐字节无损。
- **解码速度**：FloatFlux 采用后向自适应设计，解码端与编码端的计算量相同，所以单线程解码比 FLAC 这类前向自适应编解码器慢。
- **无寻址表时的损坏定位**：如果帧头损坏，同时寻址表也用不上（例如从管道读入），下一个完好帧的位置只能根据字节偏移估算。帧大小差异很大时，静音替代的范围可能偏差一帧。

## 目录

```
core/            编解码库（C99，无依赖）
cli/             ffx 命令行
foo_input_ffx/   foobar2000 输入组件
tests/           往返/损坏/标签测试（run_tests.py）、seek_test.c、api_test.c
tools/           基准测试、Scoop 清单生成脚本
bucket/          Scoop 清单（由发布流程写入）
```

## 许可证

[MIT](LICENSE)
