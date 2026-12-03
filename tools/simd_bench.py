#!/usr/bin/env python3
"""Compare the SIMD code paths of ffx on a synthetic 30 s stereo float signal.

usage: simd_bench.py path/to/ffx [workdir]
Single-threaded encode/decode times for the default path (AVX2 on capable x86)
and the baseline path (FFX_SIMD=sse2); also checks both decode to the same data."""
import math, os, random, struct, subprocess, sys, tempfile, time

FFX = os.path.abspath(sys.argv[1])
WORK = sys.argv[2] if len(sys.argv) > 2 else tempfile.mkdtemp(prefix="ffx_bench_")
os.makedirs(WORK, exist_ok=True)
rate, secs = 48000, 30
rng = random.Random(7)
src = os.path.join(WORK, "bench.wav")
if not os.path.exists(src):
    n = rate * secs
    buf = bytearray()
    ph = [0.0] * 6
    for i in range(n):
        env = 0.5 + 0.4 * math.sin(i / rate * 0.7)
        l = r = 0.0
        for k, f in enumerate((55, 110, 220, 330, 440, 880)):
            ph[k] += 2 * math.pi * f * (1 + 0.002 * math.sin(i / 9000.0)) / rate
            v = math.sin(ph[k]) / (k + 1)
            l += v; r += v * (0.8 if k % 2 else 1.1)
        noise = (rng.random() - 0.5) * 0.02
        buf += struct.pack("<ff", env * l * 0.3 + noise, env * r * 0.3 - noise)
    data = bytes(buf)
    fmt = struct.pack("<HHIIHH", 3, 2, rate, rate * 8, 8, 32)
    body = b"WAVE" + b"fmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(data)) + data
    open(src, "wb").write(b"RIFF" + struct.pack("<I", len(body)) + body)


def timed(args, env):
    t = time.perf_counter()
    subprocess.run([FFX] + args, check=True, env=env, capture_output=True)
    return time.perf_counter() - t


ver = subprocess.run([FFX, "--version"], capture_output=True, text=True).stdout.strip()
print(f"{ver}, {secs} s stereo float32, 1 thread")
print(f"{'path':6s} {'level':5s} {'encode':>8s} {'decode':>8s}")
outs = {}
for name, env in (("auto", dict(os.environ)), ("sse2", dict(os.environ, FFX_SIMD="sse2"))):
    for level in ("-0", "-1", "-2"):
        enc = os.path.join(WORK, f"b{level}.{name}.fflx")
        dec = os.path.join(WORK, f"b{level}.{name}.wav")
        te = min(timed(["-q", "-y", "-j1", level, src, "-o", enc], env) for _ in range(2))
        td = min(timed(["-q", "-y", "-j1", "-d", enc, "-o", dec], env) for _ in range(2))
        outs[(name, level)] = (open(enc, "rb").read(), open(dec, "rb").read())
        print(f"{name:6s} {level:5s} {te:7.2f}s {td:7.2f}s")
orig = open(src, "rb").read()
same = all(outs[("auto", l)] == outs[("sse2", l)] and outs[("auto", l)][1] == orig for l in ("-0", "-1", "-2"))
print("bit-identical across paths:", "yes" if same else "NO")
sys.exit(0 if same else 1)
