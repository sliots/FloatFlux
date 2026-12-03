#!/usr/bin/env python3
"""FloatFlux round-trip test suite.

usage: run_tests.py path/to/ffx [workdir] [path/to/seek_test] [path/to/api_test]

Generates WAV files covering edge cases, encodes them at several levels,
decodes them and checks the restored file is byte-identical."""
import math
import os
import random
import struct
import subprocess
import sys
import tempfile

FFX = os.path.abspath(sys.argv[1])
WORK = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] else tempfile.mkdtemp(prefix="ffx_test_")
SEEK = os.path.abspath(sys.argv[3]) if len(sys.argv) > 3 else None
API = os.path.abspath(sys.argv[4]) if len(sys.argv) > 4 else None
os.makedirs(WORK, exist_ok=True)
rng = random.Random(1234)


def chunk(cid, data):
    pad = b"\0" if len(data) & 1 else b""
    return cid + struct.pack("<I", len(data)) + data + pad


def fmt_chunk(tag, ch, rate, bits, extensible=False, mask=0):
    align = ch * bits // 8
    if not extensible:
        return chunk(b"fmt ", struct.pack("<HHIIHH", tag, ch, rate, rate * align, align, bits))
    sub = struct.pack("<H", tag) + b"\x00\x00\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71"
    body = struct.pack("<HHIIHHHHI", 0xFFFE, ch, rate, rate * align, align, bits, 22, bits, mask) + sub
    return chunk(b"fmt ", body)


def wav(path, tag, ch, rate, bits, data, extensible=False, mask=0, pre=b"", post=b"", data_size=None, rf64=False):
    size = len(data) if data_size is None else data_size
    body = b"WAVE"
    if rf64:
        body += chunk(b"ds64", struct.pack("<QQQI", 0, len(data), len(data) // max(1, ch * bits // 8), 0))
    body += fmt_chunk(tag, ch, rate, bits, extensible, mask) + pre
    body += b"data" + struct.pack("<I", 0xFFFFFFFF if rf64 else size) + data + (b"\0" if len(data) & 1 else b"") + post
    hdr = (b"RF64" + struct.pack("<I", 0xFFFFFFFF)) if rf64 else (b"RIFF" + struct.pack("<I", len(body)))
    with open(path, "wb") as f:
        f.write(hdr + body)


def f32(vals):
    return b"".join(struct.pack("<f", v) for v in vals)


def u32bits(vals):
    return b"".join(struct.pack("<I", v & 0xFFFFFFFF) for v in vals)


def ints(vals, bits):
    if bits == 8:
        return bytes((v + 128) & 0xFF for v in vals)
    if bits == 16:
        return b"".join(struct.pack("<h", v) for v in vals)
    if bits == 24:
        return b"".join(struct.pack("<i", v)[:3] for v in vals)
    return b"".join(struct.pack("<i", v) for v in vals)


def sine(n, ch, amp=0.5, f=440.0, rate=48000, noise=0.0):
    out = []
    for i in range(n):
        for c in range(ch):
            v = amp * math.sin(2 * math.pi * f * (1 + 0.1 * c) * i / rate) + noise * (rng.random() - 0.5)
            out.append(v)
    return out


cases = []


def case(name, **kw):
    cases.append((name, kw))


N = 30000
# float cases
case("f32_sine_stereo", tag=3, ch=2, rate=48000, bits=32, data=f32(sine(N, 2, noise=1e-4)))
case("f32_mono", tag=3, ch=1, rate=44100, bits=32, data=f32(sine(N, 1, noise=1e-3)))
case("f32_6ch_ext", tag=3, ch=6, rate=48000, bits=32, data=f32(sine(N // 2, 6, noise=1e-5)), extensible=True, mask=0x3F)
case("f32_3ch", tag=3, ch=3, rate=48000, bits=32, data=f32(sine(N // 2, 3, noise=1e-5)))
special = [0x00000000, 0x80000000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7FA00001, 0x00000001, 0x80000001,
           0x007FFFFF, 0x00400000, 0x3F800000, 0xBF800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x00800000, 0x80800000]
vals = []
for i in range(N * 2):
    vals.append(special[i % len(special)] if i % 97 == 0 else struct.unpack("<I", struct.pack("<f", math.sin(i / 50.0) * 0.3))[0])
case("f32_nan_inf_denorm", tag=3, ch=2, rate=48000, bits=32, data=u32bits(vals))
vals = [special[rng.randrange(len(special))] if rng.random() < 0.01 else 0 for _ in range(N * 2)]
case("f32_mostly_zero_negzero", tag=3, ch=2, rate=48000, bits=32, data=u32bits([v if v not in (0x7F800000, 0xFF800000, 0x7FC00000, 0x7FA00001) else 0x80000000 for v in vals]))
vals = [struct.unpack("<I", struct.pack("<f", (rng.random() - 0.5) * 10 ** rng.uniform(-30, 30)))[0] for _ in range(N)]
case("f32_wild_range", tag=3, ch=1, rate=48000, bits=32, data=u32bits(vals))
case("f32_denormals_only", tag=3, ch=2, rate=48000, bits=32, data=u32bits([rng.randrange(0, 0x800000) | (rng.randrange(2) << 31) for _ in range(N)]))
case("f32_white_noise", tag=3, ch=2, rate=48000, bits=32, data=f32([rng.uniform(-1, 1) for _ in range(N * 2)]))
case("f32_random_bits", tag=3, ch=2, rate=48000, bits=32, data=u32bits([rng.getrandbits(32) for _ in range(N * 2)]))
case("f32_silence", tag=3, ch=2, rate=48000, bits=32, data=f32([0.0] * N * 2))
case("f32_dc", tag=3, ch=2, rate=48000, bits=32, data=f32([0.25] * N * 2))
case("f32_int16_origin", tag=3, ch=2, rate=44100, bits=32, data=f32([round(v * 32767) / 32768.0 for v in sine(N, 2, amp=0.7, noise=0.01)]))
case("f32_fullscale_square", tag=3, ch=2, rate=48000, bits=32, data=f32([1.0 if (i // 50) % 2 else -1.0 for i in range(N * 2)]))
case("f32_huge", tag=3, ch=1, rate=48000, bits=32, data=f32([v * 1e30 for v in sine(N, 1, noise=0.01)]))
case("f32_tiny", tag=3, ch=1, rate=48000, bits=32, data=f32([v * 1e-30 for v in sine(N, 1, noise=0.01)]))
# integer cases
for bits in (8, 16, 24, 32):
    lim = (1 << (bits - 1)) - 1
    case(f"i{bits}_sine", tag=1, ch=2, rate=44100, bits=bits, data=ints([int(v * lim) for v in sine(N, 2, amp=0.9, noise=0.001)], bits))
    case(f"i{bits}_extremes", tag=1, ch=2, rate=44100, bits=bits,
         data=ints([(-lim - 1) if rng.random() < 0.5 else lim for _ in range(N * 2)], bits))
    case(f"i{bits}_noise", tag=1, ch=1, rate=96000, bits=bits, data=ints([rng.randint(-lim - 1, lim) for _ in range(N)], bits))
case("i16_ext_mono", tag=1, ch=1, rate=8000, bits=16, data=ints([int(v * 30000) for v in sine(N, 1)], 16), extensible=True, mask=4)
case("i24_wasted_bits", tag=1, ch=2, rate=48000, bits=24, data=ints([int(v * 32767) << 8 for v in sine(N, 2)], 24))
# container edge cases
case("empty", tag=3, ch=2, rate=48000, bits=32, data=b"")
case("one_sample", tag=3, ch=2, rate=48000, bits=32, data=f32([0.5, -0.5]))
case("odd_tail_and_list", tag=1, ch=1, rate=44100, bits=16, data=ints([int(v * 20000) for v in sine(1001, 1)], 16) + b"\x07",
     pre=chunk(b"bext", b"x" * 33), post=chunk(b"LIST", b"INFOISFT" + struct.pack("<I", 4) + b"ffx\0"))
case("partial_frame_bytes", tag=1, ch=2, rate=44100, bits=24, data=ints([1, 2, 3, 4], 24) + b"\x01\x02\x03")
case("rf64", tag=3, ch=2, rate=48000, bits=32, data=f32(sine(5000, 2, noise=1e-4)), rf64=True)
case("bogus_data_size", tag=3, ch=2, rate=48000, bits=32, data=f32(sine(5000, 2)), data_size=0xFFFFFFFF)

failures = 0


def run(args, **kw):
    return subprocess.run([FFX] + args, capture_output=True, **kw)


for name, kw in cases:
    src = os.path.join(WORK, name + ".wav")
    wav(src, **kw)
    for level, extra in (("-0", []), ("-1", ["--frame", "4096"]), ("-3", ["--frame", "1000"])):
        enc = os.path.join(WORK, f"{name}{level}.ffx")
        dec = os.path.join(WORK, f"{name}{level}.out.wav")
        r = run(["-q", "-y", "-v", level] + extra + [src, "-o", enc])
        if r.returncode:
            print(f"FAIL encode {name} {level}: {r.stderr.decode().strip()}")
            failures += 1
            continue
        r = run(["-q", "-y", "-d", enc, "-o", dec])
        if r.returncode:
            print(f"FAIL decode {name} {level}: {r.stderr.decode().strip()}")
            failures += 1
            continue
        if open(src, "rb").read() != open(dec, "rb").read():
            print(f"FAIL mismatch {name} {level}")
            failures += 1
            continue
        # verify with every SIMD path (on x86 the encoder used AVX2 when available)
        for env in (None, dict(os.environ, FFX_SIMD="sse2")):
            r = run(["-q", "-t", enc], env=env)
            if r.returncode:
                print(f"FAIL test {name} {level} {'sse2' if env else ''}: {r.stderr.decode().strip()}")
                failures += 1
        if SEEK:
            r = subprocess.run([SEEK, enc, "50"], capture_output=True)
            if r.returncode:
                print(f"FAIL seek {name} {level}: {r.stderr.decode().strip()}")
                failures += 1
    print(f"ok   {name:28s} {os.path.getsize(enc) * 100.0 / max(1, os.path.getsize(src)):7.2f}%")

# stdin streaming encode + stdout decode
src = os.path.join(WORK, "f32_sine_stereo.wav")
enc = os.path.join(WORK, "stdin.ffx")
with open(src, "rb") as f:
    r = subprocess.run([FFX, "-q", "-y", "-", "-o", enc], stdin=f, capture_output=True)
r2 = subprocess.run([FFX, "-q", "-d", enc, "-o", "-"], capture_output=True)
if r.returncode or r2.returncode or r2.stdout != open(src, "rb").read():
    print("FAIL stdin/stdout streaming", r.stderr, r2.stderr)
    failures += 1
else:
    print("ok   stdin/stdout streaming")
# decode from a pipe (non-seekable input)
with open(enc, "rb") as f:
    r3 = subprocess.run([FFX, "-q", "-d", "-", "-o", "-"], stdin=f, capture_output=True)
if r3.returncode or r3.stdout != open(src, "rb").read():
    print("FAIL decode from pipe", r3.stderr)
    failures += 1
else:
    print("ok   decode from pipe")

# corruption must be detected, never crash
data = bytearray(open(enc, "rb").read())
for trial in range(40):
    bad = bytearray(data)
    for _ in range(rng.randint(1, 8)):
        p = rng.randrange(80, len(bad))
        bad[p] ^= 1 << rng.randrange(8)
    path = os.path.join(WORK, "corrupt.ffx")
    open(path, "wb").write(bad)
    r = run(["-q", "-t", path])
    if r.returncode == 0 or r.returncode < 0:
        print(f"FAIL corruption trial {trial}: rc={r.returncode}")
        failures += 1
        break
else:
    print("ok   corruption detected (40 trials)")
# truncation
open(os.path.join(WORK, "trunc.ffx"), "wb").write(data[: len(data) // 2])
r = run(["-q", "-t", os.path.join(WORK, "trunc.ffx")])
print("ok   truncation detected" if r.returncode > 0 else f"FAIL truncation rc={r.returncode}")
failures += 0 if r.returncode > 0 else 1

# damaged files: lost frames become silence, the rest is decoded, length is kept
def frame_offsets(blob):
    seek = struct.unpack_from("<Q", blob, 48)[0]
    cnt = struct.unpack_from("<I", blob, seek + 4)[0]
    return seek, [struct.unpack_from("<Q", blob, seek + 8 + 8 * k)[0] for k in range(cnt)]


src = os.path.join(WORK, "f32_sine_stereo.wav")
orig = open(src, "rb").read()
FL, ALIGN = 4096, 8
hlen = len(orig) - N * ALIGN
enc = os.path.join(WORK, "dmg.ffx")
run(["-q", "-y", "--frame", str(FL), src, "-o", enc])
good = open(enc, "rb").read()
seek_off, offs = frame_offsets(good)


def check_damage(label, blob, lost, pipe=False, want_rc=1):
    global failures
    path = os.path.join(WORK, "dmg_case.ffx")
    out = os.path.join(WORK, "dmg_case.wav")
    open(path, "wb").write(blob)
    if pipe:
        r = subprocess.run([FFX, "-q", "-d", "-", "-o", "-"], input=blob, capture_output=True)
        dec = r.stdout
    else:
        r = run(["-q", "-y", "-d", path, "-o", out])
        dec = open(out, "rb").read() if os.path.exists(out) else b""
    ok = r.returncode == want_rc and len(dec) == len(orig)
    for k in range(len(offs)):
        a, b = hlen + k * FL * ALIGN, min(hlen + (k + 1) * FL * ALIGN, hlen + N * ALIGN)
        want = bytes(b - a) if k in lost else orig[a:b]
        if dec[a:b] != want:
            ok = False
    if dec[:hlen] != orig[:hlen]:
        ok = False
    t = run(["-q", "-t", path])
    if t.returncode != 1 and blob != good:
        ok = False
    if not ok:
        print(f"FAIL damage {label}: rc={r.returncode} len={len(dec)}/{len(orig)} {r.stderr.decode().strip()[:300]}")
        failures += 1
    else:
        print(f"ok   damage {label}")


def flip(blob, pos):
    b = bytearray(blob); b[pos] ^= 0x55; return bytes(b)


check_damage("payload (file)", flip(good, offs[3] + 100), {3})
check_damage("payload (pipe)", flip(good, offs[3] + 100), {3}, pipe=True)
check_damage("two frames (file)", flip(flip(good, offs[2] + 50), offs[5] + 70), {2, 5})
check_damage("header, seek table used (file)", flip(good, offs[3]), set(), want_rc=0)
check_damage("header, resync (pipe)", flip(good, offs[3]), {3}, pipe=True)
check_damage("header + next frame (pipe)", flip(flip(good, offs[3] + 2), offs[4] + 200), {3, 4}, pipe=True)
check_damage("seek table (file)", flip(good, seek_off + 12), set(), want_rc=0)
check_damage("seek table + header (file)", flip(flip(good, seek_off + 12), offs[6] + 1), {6})
check_damage("truncated (file)", good[:offs[5] + 30], {5, 6, 7})
check_damage("truncated (pipe)", good[:offs[5] + 30], {5, 6, 7}, pipe=True)

# tags: WAV LIST/INFO import, --tag / --picture, in-place edit, audio untouched
def check(label, cond, detail=""):
    global failures
    if cond:
        print(f"ok   {label}")
    else:
        print(f"FAIL {label} {detail}")
        failures += 1


info_list = chunk(b"LIST", b"INFO" + chunk(b"INAM", "Caf\xe9 Song\0".encode("latin-1")) + chunk(b"IART", "歌手\0".encode()))
tsrc = os.path.join(WORK, "tagged.wav")
wav(tsrc, 3, 2, 48000, 32, f32(sine(9000, 2, noise=1e-3)), post=info_list)
pic = os.path.join(WORK, "cover.png")
open(pic, "wb").write(b"\x89PNG\r\n\x1a\n" + bytes(range(256)) * 20)
tenc = os.path.join(WORK, "tagged.ffx")
r = run(["-q", "-y", "--tag", "Album=Test Album", "--picture", pic, tsrc, "-o", tenc])
out = run(["-i", tenc]).stdout.decode("utf-8", "replace")
check("tags: WAV INFO imported + --tag + --picture", r.returncode == 0 and "Café Song" in out and "歌手" in out and "Test Album" in out and "cover.png, PNG" in out, out)
size_before = os.path.getsize(tenc)
r = run(["-q", "-e", "--tag", "Album=", "--tag", "Genre=Ambient", "--remove-tag", "Cover Art (Front)", tenc])
out = run(["-i", tenc]).stdout.decode("utf-8", "replace")
check("tags: in-place edit", r.returncode == 0 and "Ambient" in out and "Test Album" not in out and "cover.png" not in out and os.path.getsize(tenc) < size_before, out)
r = run(["-q", "-e", "--clear-tags", tenc])
dec = os.path.join(WORK, "tagged.out.wav")
r2 = run(["-q", "-y", "-d", tenc, "-o", dec])
check("tags: audio and WAV chunks unchanged after edits", r.returncode == 0 and r2.returncode == 0 and open(dec, "rb").read() == open(tsrc, "rb").read() and "Tags" not in run(["-i", tenc]).stdout.decode())

# non-ASCII file names and arguments (UTF-8 / wide-char paths on Windows)
usrc = os.path.join(WORK, "テスト_ñ.wav")
open(usrc, "wb").write(open(tsrc, "rb").read())
uenc, udec = os.path.join(WORK, "テスト_ñ.ffx"), os.path.join(WORK, "テスト_ñ.out.wav")
r = run(["-q", "-y", "--tag", "Title=日本語タイトル", usrc])
r2 = run(["-q", "-y", "-d", uenc, "-o", udec])
out = run(["-i", uenc]).stdout.decode("utf-8", "replace")
check("unicode paths and tag arguments", r.returncode == 0 and r2.returncode == 0 and "日本語タイトル" in out and
      open(udec, "rb").read() == open(usrc, "rb").read(), r.stderr.decode("utf-8", "replace") + out)

# library API: ffx_encoder / ffx_decoder / tag helpers; files must be valid for the CLI
if API:
    r = subprocess.run([API, WORK], capture_output=True)
    print(r.stdout.decode().strip())
    check("api test", r.returncode == 0, r.stderr.decode())
    for name in ("api_f32", "api_i24_6ch", "api_i16_mono", "api_i8", "api_empty"):
        a = os.path.join(WORK, name + ".ffx")
        w1, a2, w2 = (os.path.join(WORK, name + x) for x in (".wav", ".2.ffx", ".2.wav"))
        ok = run(["-q", "-t", a]).returncode == 0 and run(["-q", "-y", "-d", a, "-o", w1]).returncode == 0
        ok = ok and run(["-q", "-y", w1, "-o", a2]).returncode == 0 and run(["-q", "-y", "-d", a2, "-o", w2]).returncode == 0
        wb = open(w1, "rb").read() if ok else b""
        ok = ok and wb == open(w2, "rb").read() and wb[:4] == b"RIFF" and struct.unpack_from("<I", wb, 4)[0] == len(wb) - 8
        check(f"api file {name}: valid WAV, CLI round trip", ok)

print(f"\n{len(cases)} cases, {failures} failures")
sys.exit(1 if failures else 0)
