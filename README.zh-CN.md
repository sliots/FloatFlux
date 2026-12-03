# FloatFlux (`.ffx`)

[English](README.md) | **简体中文**

[![Build](https://github.com/sliots/FloatFlux/actions/workflows/build.yml/badge.svg)](https://github.com/sliots/FloatFlux/actions/workflows/build.yml)
![Version](https://img.shields.io/badge/version-1.0.0-blue)
![Language](https://img.shields.io/badge/language-C99-informational)
![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20macOS%20%7C%20Linux-lightgrey)
![PCM](https://img.shields.io/badge/PCM-float32%20%7C%20int%208%2F16%2F24%2F32-brightgreen)
![foobar2000](https://img.shields.io/badge/foobar2000-input%20component-orange)
![vs WavPack](https://img.shields.io/badge/vs%20WavPack%20--hh-13%25%20smaller-success)

FloatFlux 是一个无损音频编解码器，针对 **32 位浮点 PCM** 优化，也支持 8/16/24/32 位整数 PCM。
它包括命令行工具 `ffx` 和 foobar2000 输入组件 `foo_input_ffx`，用来替代 WavPack。

## 主要特性

**通用**
- 无损：解码结果与原 WAV **逐字节一致**，WAV 头、LIST/bext 等附加块、奇数填充字节都会保留。
- 一个命令行工具完成所有操作：`ffx` 编码、`-d` 解码、`-t` 校验、`-i` 查看信息，扩展名 `.ffx`。
- 核心库为 C99，不依赖任何第三方库。

**支持的输入**
- 容器：RIFF WAVE、RF64、WAVE_FORMAT_EXTENSIBLE。
- 采样格式：8/16/24/32 位整数 PCM，32 位 IEEE 浮点。
- 声道数和采样率不限。
- NaN、±Inf、非规格化数、-0.0 都能无损保留。

**压缩**
- 5 个级别（`-0` 到 `-4`），默认 `-1`。
- 级别 3/4 只在编码时为每帧尝试多组预测器参数，解码速度与级别 2 相同。
- 预测部分是一串后向自适应预测器：先是带立体声交叉项的 NLMS，再接长阶符号 LMS（NEON/SSE2 加速）。
- 残差用自适应 Golomb 编码，最关键的那几位交给带上下文建模的二进制区间编码器。
- 浮点样本会拆成整数部分和尾数位分开编码，因此由整数音源转成的浮点文件，压缩后与原整数文件大小几乎相同。

**速度**
- 帧与帧相互独立，编码和解码都能多线程并行（`-j N`）。
- 只用整数运算，x86、ARM 和纯标量实现的结果逐位一致。

**可靠性**
- 每帧有 CRC32，整个数据流有 MD5。
- `-t` 只校验不输出文件；`-v` 在编码完成后逐帧解码并与原始数据比对。
- 经过 ASan/UBSan 模糊测试：遇到损坏的输入只会报错，不会崩溃。

**易用性**
- 支持从 stdin 读入、解码到 stdout（用 `-` 表示），可以直接作为 foobar2000 转换器的编码器。
- foobar2000 组件支持播放、采样级精确寻址和 APEv2 标签编辑。

## 测试结果

测试环境：Apple M1（8 核），对比 WavPack 5.9.0。表中时间是处理整批文件的总耗时，包括读写文件。

**测试语料：** 共 8 个文件、277 MiB，包括：
- float32 的音乐、混音、人声；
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
- 默认级别 `-1` 在每个文件上都比 WavPack 的最强模式 `-hhx3` 压得更小，总体积比 `-hh` 小约 13%。
- 多线程时，编码和解码耗时与 WavPack `-hh` 相当或更快。
- 单线程解码速度约为 `-hh` 的 0.8 倍。foobar2000 播放时仍有实时的 100 倍以上，不会成为瓶颈。

想在自己的音乐库上复现：`tools/bench_vs_wavpack.sh <wav目录> ./ffx`

## 构建

macOS / Linux：

```sh
make            # 生成 ./ffx
make test       # 往返 + 寻址 + 损坏检测测试
```

Windows（CLI）：

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
```

foobar2000 组件（Visual Studio 2022，v143 工具集）：

1. 下载 [foobar2000 SDK](https://www.foobar2000.org/SDK)，解压到仓库根目录的 `sdk\` 下，应能看到 `sdk\foobar2000\` 和 `sdk\pfc\` 两个目录。SDK 放在别处时，用 MSBuild 属性 `FB2K_SDK` 指定路径。
2. 打开 `foo_input_ffx\foo_input_ffx.sln`，选择 Release | x86 或 x64 编译。
3. 生成的文件在 `foo_input_ffx\bin\<平台>\Release\foo_input_ffx.dll`。
4. 打包：建一个 zip，x86 版 DLL 放在根目录，x64 版放在 `x64\` 子目录，再把扩展名改成 `.fb2k-component`。

[GitHub Actions](.github/workflows/build.yml) 会在每次推送时自动完成以上全部步骤，产出 `ffx.exe` 和 `foo_input_ffx.fb2k-component`。

## 命令行

```
ffx [选项] file.wav ...        编码为 file.ffx
ffx -d [选项] file.ffx ...     解码为 file.wav
ffx -t file.ffx ...            完整性校验（CRC + MD5）
ffx -i file.ffx ...            显示信息

-0 .. -4   压缩级别：0 快速，1 普通（默认），2 高，3 极高（编码慢），4 疯狂（编码很慢）
-o PATH    输出文件（仅限单个输入；与 -d 一起用时 '-' 表示 stdout）
-j N       线程数（默认使用全部核心）
-v         编码后逐帧解码比对
-y         覆盖已存在的输出文件
-q         安静模式
```

输入写 `-` 表示从 stdin 读取，此时必须用 `-o` 指定输出文件。

## 在 foobar2000 中使用

**播放**：通过 Preferences → Components → Install… 安装 `foo_input_ffx.fb2k-component`，就能播放和寻址 `.ffx` 文件，也能编辑 APEv2 标签。浮点音源会原样以 32 位浮点输出，没有精度损失。

**转换（编码）**：在 Converter → Output format → Add New 中按下表填写：

| 项目 | 值 |
|---|---|
| Encoder | `ffx.exe` 的完整路径 |
| Extension | `ffx` |
| Parameters | `-q -y -1 - -o %d` |
| Format is | Lossless |
| Highest BPS mode supported | 32 |

如果要保留浮点精度，需要在转换器的输出设置里把位深设为 32 位浮点。标签不由 `ffx` 写入，而是编码完成后由 foobar2000 通过本组件写入。

## 算法概要

1. **浮点 → 整数**：
   - 每 4096 帧为一个块，按块内最大指数确定一个 2 的幂网格，把样本截断到这个网格上，得到整数部分 X。
   - 网格以下的尾数位作为 "extra bits" 原样存储。由整数音源转成的浮点文件，这部分全是零，会被自动省略。
   - NaN/Inf/非规格化数/-0.0 作为例外样本逐个原样保存。
   - 块内所有样本共同为零的低位（wasted bits）会被去掉。
2. **预测级联**：每一级只依赖自己的历史数据，编码端和解码端执行完全相同的计算。依次为：
   1. 一阶差分；
   2. 1–2 级 64 位定点归一化 LMS（含立体声交叉项）；
   3. 0–3 级长阶 int16 符号 LMS（NEON/SSE2 加速）；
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
[标签]   可选 APEv2（由 foobar2000 等写入）
```

固定头为小端序，依次包含：
- 标识 `"FFLX"`、版本、标志；
- 样本类型、位深、声道数、采样率；
- 总采样帧数、帧长、声道掩码；
- MD5；
- 寻址表偏移；
- 尾部偏移和长度；
- 头部长度；
- CRC32。

详见 `core/ffx_format.c` 顶部注释。

默认帧长约 5.5 秒（48 kHz 时为 262144 帧），一次寻址最多只需解码一帧。

## 已知限制

- **输入格式**：
  - 不支持 64 位浮点 PCM，WavPack 同样不支持。
  - 只接受 WAV/RF64，不支持 W64、AIFF、CAF。
- **编码模式**：没有混合（hybrid）或有损模式。
- **foobar2000 中的 32 位整数 PCM**：会按 foobar2000 内部的 float 处理，所有解码器都是如此。用 CLI 解码则始终逐字节无损。
- **解码速度**：FloatFlux 采用后向自适应设计，解码端和编码端的计算量相同。因此单线程解码比 FLAC 这类前向自适应编解码器慢。

## 目录

```
core/            编解码库（C99，无依赖）
cli/             ffx 命令行
foo_input_ffx/   foobar2000 输入组件
tests/           往返测试（run_tests.py）、寻址测试（seek_test.c）
tools/           开发用 bench、对比脚本
```
