# FloatFlux (`.ffx`)

针对 **32 位浮点 PCM** 优化的无损音频编解码器，同时支持 8/16/24/32 位整数 PCM。
包含命令行工具 `ffx` 和 foobar2000 输入组件 `foo_input_ffx`，用于替代 WavPack。

- 无损：解码结果与原 WAV **逐字节一致**（包括 WAV 头、LIST/bext 等附加块、奇数填充字节）
- 每帧 CRC32 + 全流 MD5 校验
- NaN / Inf / 非规格化数 / -0.0 全部无损保留
- 多线程编解码（帧间独立）
- 采样级精确寻址；foobar2000 中支持 APEv2 标签读写

## 测试结果

语料：8 个文件，共 277 MiB（float32 音乐/混音/人声、16 位源转 float、重采样+增益后的真浮点、24 位/96 kHz 整数及其 float 版本、16 位整数）。
Apple M1（8 核），WavPack 5.9.0。时间为整批文件的总耗时（含文件读写）。

| 编码器 | 线程 | 体积 | 编码 | 解码 |
|---|---|---|---|---|
| **ffx -0** | 全部 | **44.49%** | 1.51s | 1.36s |
| **ffx -1（默认）** | 全部 | **42.84%** | 1.74s | 1.49s |
| ffx -2 | 全部 | 42.54% | 2.47s | 1.96s |
| ffx -3 | 全部 | 42.18% | 6.27s | 2.07s |
| WavPack -f | 全部 | 53.22% | 1.06s | 0.79s |
| WavPack（默认） | 全部 | 50.85% | 1.41s | 0.99s |
| WavPack -h | 全部 | 50.17% | 2.08s | 1.31s |
| WavPack -hh | 全部 | 49.49% | 2.73s | 1.56s |
| WavPack -hhx3 | 全部 | 47.86% | 10.73s | 1.58s |
| ffx -1 | 1 | 42.84% | 6.64s | 6.12s |
| WavPack -hh | 1 | 49.49% | 7.22s | 4.82s |
| WavPack（默认） | 1 | 50.85% | 3.88s | 3.07s |

逐文件体积（相对原 WAV）：

| 文件 | WavPack 默认 | WavPack -hh | WavPack -hhx3 | ffx -0 | ffx -1 | ffx -3 |
|---|---|---|---|---|---|---|
| music_f32 | 55.67% | 55.17% | 50.89% | 47.90% | 47.19% | 47.01% |
| premix_f32 | 57.35% | 56.73% | 55.23% | 54.82% | 54.04% | 53.12% |
| song_dsp_f32（真浮点） | 68.72% | 67.15% | 66.93% | 67.27% | 66.51% | 66.03% |
| song_i16 | 55.51% | 52.00% | 51.05% | 51.58% | 50.39% | 49.41% |
| song_i16asf32 | 27.76% | 26.01% | 25.53% | 25.80% | 25.20% | 24.71% |
| song_i24_96k | 55.92% | 54.28% | 52.05% | 43.68% | 40.32% | 39.33% |
| song_i24asf32_96k | 41.95% | 40.71% | 39.04% | 32.77% | 30.25% | 29.50% |
| voice_f32 | 57.30% | 56.31% | 56.09% | 54.76% | 53.91% | 53.75% |

结论：默认级别 `-1` 在每个文件上都比 WavPack 最强模式 `-hhx3` 更小，总体积比 `-hh` 小约 13%；
多线程下编解码耗时与 WavPack `-hh` 相当或更快。单线程解码约为 WavPack `-hh` 的 0.8 倍速度
（foobar2000 播放约为实时的 100 倍以上，不构成瓶颈）。

用自己的音乐库复现：`tools/bench_vs_wavpack.sh <wav目录> ./ffx`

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

1. 下载 [foobar2000 SDK](https://www.foobar2000.org/SDK)，解压到仓库根目录的 `sdk\`
   （应得到 `sdk\foobar2000\` 与 `sdk\pfc\`；也可通过 MSBuild 属性 `FB2K_SDK` 指向其他位置）。
2. 打开 `foo_input_ffx\foo_input_ffx.sln`，选择 Release | x86 / x64 编译。
3. 输出：`foo_input_ffx\bin\<平台>\Release\foo_input_ffx.dll`。
   打包：把 x86 版 `foo_input_ffx.dll` 放在 zip 根目录、x64 版放在 `x64\` 子目录，改扩展名为 `.fb2k-component`。

`.github/workflows/build.yml` 会在 GitHub Actions 上自动完成以上全部步骤并产出 `ffx.exe` 与 `foo_input_ffx.fb2k-component`。

## 命令行

```
ffx [选项] file.wav ...        编码为 file.ffx
ffx -d [选项] file.ffx ...     解码为 file.wav
ffx -t file.ffx ...            完整性校验（CRC + MD5）
ffx -i file.ffx ...            显示信息

-0 .. -4   压缩级别：0 快速，1 普通（默认），2 高，3 极高（编码慢），4 疯狂（编码很慢）
-o PATH    输出文件（仅单个输入；-d 时 '-' 表示 stdout）
-j N       线程数（默认全部核心）
-v         编码后逐帧解码比对
-y         覆盖已存在的输出文件
-q         安静模式
```

输入 `-` 表示从 stdin 读取（需要 `-o`）。支持 RIFF/RF64 WAVE：PCM 8/16/24/32 位，IEEE float 32 位，WAVE_FORMAT_EXTENSIBLE。
解码速度只与级别 0–2 有关；级别 3/4 只是在编码时为每帧尝试多组预测器参数，解码速度与级别 2 相同。

## foobar2000 中使用

**播放**：安装 `foo_input_ffx.fb2k-component`（Preferences → Components → Install…），即可播放、寻址 `.ffx`，并编辑标签（APEv2）。
浮点源以 32 位浮点原样输出，无精度损失。

**转换（编码）**：Converter → Output format → Add New：

| 项目 | 值 |
|---|---|
| Encoder | `ffx.exe` 的完整路径 |
| Extension | `ffx` |
| Parameters | `-q -y -1 - -o %d` |
| Format is | Lossless |
| Highest BPS mode supported | 32 |

若需要保留浮点，在转换器的输出设置中将位深设为 32 位浮点。标签由 foobar2000 在编码完成后写入（通过本组件）。

## 算法概要

1. **浮点 → 整数**：每 4096 帧为一个块，取块内最大指数确定 2 的幂网格，把样本截断到该网格得到整数部分 X；
   网格以下的尾数位作为 "extra bits" 原样存储（整数源的浮点文件这部分全为零，自动省略）。
   NaN/Inf/非规格化数/-0.0 作为例外样本逐个原样保存。块内公共低位零（wasted bits）自动去除。
2. **预测级联**（每级只依赖自身历史，编解码完全对称）：
   一阶差分 → 1–2 级 64 位定点归一化 LMS（含立体声交叉项）→ 0–3 级长阶 int16 符号 LMS（NEON/SSE2）→ 2 阶符号 LMS 修正。
3. **熵编码**：自适应 Golomb 参数；商（一元码）和余数最高位用带上下文的自适应二进制区间编码，其余位原样输出。

所有运算均为整数，x86 / ARM / 标量路径逐位一致。

## 文件格式

```
文件头   80 字节固定头 + 原始文件中 PCM 数据之前的字节（head wrapper）
帧       "FXFR" u32 载荷长度, u32 采样帧数, u32 CRC32(载荷), 载荷   （重复）
寻址表   "FXSK" u32 数量, u64 帧偏移[数量], u32 CRC32
尾部     原始文件中 PCM 数据之后的字节（tail wrapper）
[标签]   可选 APEv2（由 foobar2000 等写入）
```

固定头（小端）：`"FFLX"`、版本、标志、样本类型、位深、声道数、采样率、总采样帧数、帧长、声道掩码、MD5、寻址表偏移、尾部偏移/长度、头部长度、CRC32。
详见 `core/ffx_format.c` 顶部注释。帧长默认约 5.5 秒（48 kHz 时 262144 帧），寻址时最多解码一帧。

## 已知限制

- 不支持 64 位浮点 PCM（WavPack 同样不支持）；输入仅限 WAV/RF64（不支持 W64 / AIFF / CAF）。
- 没有混合/有损模式。
- 32 位整数 PCM 在 foobar2000 中按其内部 float 处理（与所有解码器相同）；CLI 解码始终逐字节无损。
- foobar2000 组件的源码已用官方 SDK 头文件完成编译检查，但 Windows DLL 需在 Windows 上（或通过 CI）编译。

## 目录

```
core/            编解码库（C99，无依赖）
cli/             ffx 命令行
foo_input_ffx/   foobar2000 输入组件
tests/           往返测试（run_tests.py）、寻址测试（seek_test.c）
tools/           开发用 bench、对比脚本
```
