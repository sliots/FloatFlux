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
        enc = os.path.join(WORK, f"{name}{level}.fflx")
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
enc = os.path.join(WORK, "stdin.fflx")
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
    path = os.path.join(WORK, "corrupt.fflx")
    open(path, "wb").write(bad)
    r = run(["-q", "-t", path])
    if r.returncode == 0 or r.returncode < 0:
        print(f"FAIL corruption trial {trial}: rc={r.returncode}")
        failures += 1
        break
else:
    print("ok   corruption detected (40 trials)")
# truncation
open(os.path.join(WORK, "trunc.fflx"), "wb").write(data[: len(data) // 2])
r = run(["-q", "-t", os.path.join(WORK, "trunc.fflx")])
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
enc = os.path.join(WORK, "dmg.fflx")
run(["-q", "-y", "--frame", str(FL), src, "-o", enc])
good = open(enc, "rb").read()
seek_off, offs = frame_offsets(good)


def check_damage(label, blob, lost, pipe=False, want_rc=1):
    global failures
    path = os.path.join(WORK, "dmg_case.fflx")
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
# format 2: the frame index and length are covered by the CRC, so a damaged
# header is rebuilt exactly from the seek table, and found exactly when streaming
check_damage("length field, seek table used (file)", flip(good, offs[3] + 5), set(), want_rc=0)
check_damage("length field, exact resync (pipe)", flip(good, offs[3] + 5), {3}, pipe=True)
check_damage("index field (pipe)", flip(good, offs[4] + 13), {4}, pipe=True)
check_damage("three headers (pipe)", flip(flip(flip(good, offs[1] + 4), offs[2] + 9), offs[3]), {1, 2, 3}, pipe=True)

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
tenc = os.path.join(WORK, "tagged.fflx")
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
uenc, udec = os.path.join(WORK, "テスト_ñ.fflx"), os.path.join(WORK, "テスト_ñ.out.wav")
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
        a = os.path.join(WORK, name + ".fflx")
        w1, a2, w2 = (os.path.join(WORK, name + x) for x in (".wav", ".2.fflx", ".2.wav"))
        ok = run(["-q", "-t", a]).returncode == 0 and run(["-q", "-y", "-d", a, "-o", w1]).returncode == 0
        ok = ok and run(["-q", "-y", w1, "-o", a2]).returncode == 0 and run(["-q", "-y", "-d", a2, "-o", w2]).returncode == 0
        wb = open(w1, "rb").read() if ok else b""
        ok = ok and wb == open(w2, "rb").read() and wb[:4] == b"RIFF" and struct.unpack_from("<I", wb, 4)[0] == len(wb) - 8
        check(f"api file {name}: valid WAV, CLI round trip", ok)

# ---- other source formats: restored byte-exact, also convertible to WAV ----------
def be_ints(vals, bits, signed8=True):
    if bits == 8:
        return bytes(v & 0xFF for v in vals)
    if bits == 16:
        return b"".join(struct.pack(">h", v) for v in vals)
    if bits == 24:
        return b"".join(struct.pack(">i", v)[1:] for v in vals)
    return b"".join(struct.pack(">i", v) for v in vals)


def le_ints(vals, bits):
    if bits == 8:
        return bytes(v & 0xFF for v in vals)   # signed 8-bit
    return ints(vals, bits)


def ext80(rate):
    e = 16383 + 63
    m = int(rate)
    while m < (1 << 63):
        m <<= 1
        e -= 1
    return struct.pack(">HQ", e, m)


def ichunk(cid, data):   # big-endian IFF chunk
    return cid + struct.pack(">I", len(data)) + data + (b"\0" if len(data) & 1 else b"")


def aiff(ch, rate, ssize, data, comp=None, pre=b"", post=b""):
    frames = len(data) // (ch * ((ssize + 7) // 8))
    comm = struct.pack(">hIh", ch, frames, ssize) + ext80(rate)
    if comp:
        comm += comp + b"\x00\x00"
    body = (b"AIFC" + ichunk(b"FVER", struct.pack(">I", 0xA2805140)) if comp else b"AIFF") + ichunk(b"COMM", comm) + pre
    body += ichunk(b"SSND", struct.pack(">II", 0, 0) + data) + post
    return b"FORM" + struct.pack(">I", len(body)) + body


def caf(ch, rate, bits, is_float, le, data, unknown_size=False, mask=0, info=None):
    align = ch * bits // 8
    desc = struct.pack(">d", float(rate)) + b"lpcm" + struct.pack(">IIIII", (1 if is_float else 0) | (2 if le else 0), align, 1, ch, bits)
    out = b"caff" + struct.pack(">HH", 1, 0) + b"desc" + struct.pack(">q", len(desc)) + desc
    if mask:
        chan = struct.pack(">III", 1 << 16, mask, 0)
        out += b"chan" + struct.pack(">q", len(chan)) + chan
    if info:
        body = struct.pack(">I", len(info)) + b"".join(k.encode() + b"\0" + v.encode() + b"\0" for k, v in info)
        out += b"info" + struct.pack(">q", len(body)) + body
    out += b"data" + struct.pack(">q", -1 if unknown_size else len(data) + 4) + b"\0\0\0\0" + data
    return out


W64T = bytes([0xF3, 0xAC, 0xD3, 0x11, 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A])


def w64(tag, ch, rate, bits, data):
    align = ch * bits // 8
    fmt = struct.pack("<HHIIHH", tag, ch, rate, rate * align, align, bits)
    def ck(name, d):
        return name + W64T + struct.pack("<Q", len(d) + 24) + d + b"\0" * ((8 - len(d) % 8) % 8)
    body = b"wave" + W64T + ck(b"fmt ", fmt) + ck(b"data", data)
    return bytes([0x72, 0x69, 0x66, 0x66, 0x2E, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00]) + struct.pack("<Q", len(body) + 24) + body


def id3v2(frames, ver=3):
    def fr(fid, payload):
        size = struct.pack(">I", len(payload)) if ver == 3 else bytes([(len(payload) >> s) & 127 for s in (21, 14, 7, 0)])
        return fid + size + b"\0\0" + payload
    body = b"".join(fr(f, p) for f, p in frames)
    sz = bytes([(len(body) >> s) & 127 for s in (21, 14, 7, 0)])
    return b"ID3" + bytes([ver, 0, 0]) + sz + body


def wav_samples(blob):
    """(fmt tag, channels, rate, bits, data bytes) of a WAV file"""
    p, tag = 12, None
    while p + 8 <= len(blob):
        cid, sz = blob[p:p + 4], struct.unpack_from("<I", blob, p + 4)[0]
        if cid == b"fmt ":
            tag, ch, rate, _, _, bits = struct.unpack_from("<HHIIHH", blob, p + 8)
            if tag == 0xFFFE:
                tag = struct.unpack_from("<H", blob, p + 8 + 24)[0]
        if cid == b"data":
            return tag, ch, rate, bits, blob[p + 8:p + 8 + sz]
        p += 8 + sz + (sz & 1)
    return None


FMT = os.path.join(WORK, "formats")
os.makedirs(FMT, exist_ok=True)
vals16 = [int(v * 30000) for v in sine(6000, 2, noise=0.01)]
vals24 = [int(v * 8000000) for v in sine(5000, 1, noise=0.001)]
vals8 = [int(v * 120) for v in sine(4000, 2)]
fl = sine(5000, 2, noise=1e-4)
pic_jpg = b"\xff\xd8\xff\xe0" + bytes(range(200))
id3 = id3v2([(b"TIT2", b"\x01" + "ID3 タイトル".encode("utf-16")), (b"TPE1", b"\x00Artist ID3"),
             (b"APIC", b"\x00image/jpeg\0\x03\0" + pic_jpg)])
fmt_cases = [
    ("aiff_i16", aiff(2, 44100, 16, be_ints(vals16, 16), pre=ichunk(b"NAME", b"AIFF Name") + ichunk(b"ANNO", b"note"), post=ichunk(b"ID3 ", id3)), ".aiff", (1, 16, le_ints(vals16, 16))),
    ("aiff_i24", aiff(1, 96000, 24, be_ints(vals24, 24)), ".aiff", (1, 24, le_ints(vals24, 24))),
    ("aiff_i20", aiff(1, 48000, 20, be_ints([v << 4 for v in vals24[:3000]], 24)), ".aiff", None),
    ("aiff_i8", aiff(2, 22050, 8, be_ints(vals8, 8)), ".aiff", (1, 8, bytes((v + 128) & 255 for v in vals8))),
    ("aifc_sowt", aiff(2, 44100, 16, le_ints(vals16, 16), comp=b"sowt"), ".aiff", (1, 16, le_ints(vals16, 16))),
    ("aifc_fl32", aiff(2, 48000, 32, b"".join(struct.pack(">f", v) for v in fl), comp=b"fl32"), ".aiff", (3, 32, f32(fl))),
    ("caf_f32_le", caf(2, 48000, 32, True, True, f32(fl), mask=3, info=[("title", "CAF Title"), ("artist", "CAF Artist")]), ".caf", (3, 32, f32(fl))),
    ("caf_i24_be", caf(1, 96000, 24, False, False, be_ints(vals24, 24)), ".caf", (1, 24, le_ints(vals24, 24))),
    ("caf_i16_unknown_size", caf(2, 44100, 16, False, False, be_ints(vals16, 16), unknown_size=True), ".caf", (1, 16, le_ints(vals16, 16))),
    ("w64_f32", w64(3, 2, 48000, 32, f32(fl)), ".w64", (3, 32, f32(fl))),
    ("w64_i24_odd", w64(1, 1, 44100, 24, le_ints(vals24[:1001], 24)), ".w64", (1, 24, le_ints(vals24[:1001], 24))),
]
for name, blob, ext, expect in fmt_cases:
    src = os.path.join(FMT, name + ".src" + ext)
    open(src, "wb").write(blob)
    enc = os.path.join(FMT, name + ".fflx")
    r = run(["-q", "-y", "-v", src, "-o", enc])
    r2 = run(["-q", "-y", "-d", enc])           # default name: original extension
    out = os.path.join(FMT, name + ext)
    ok = r.returncode == 0 and r2.returncode == 0 and os.path.exists(out) and open(out, "rb").read() == blob
    ok = ok and run(["-q", "-t", enc]).returncode == 0
    if ok and expect:
        r3 = run(["-q", "-y", "-d", "--wav", enc])
        ws = wav_samples(open(os.path.join(FMT, name + ".wav"), "rb").read()) if r3.returncode == 0 else None
        ok = ws is not None and ws[0] == expect[0] and ws[3] == expect[1] and ws[4] == expect[2]
    check(f"format {name}: restored byte-exact" + (", --wav matches" if expect else ""), ok, (r.stderr + r2.stderr).decode())

# raw PCM in and out
rawd = be_ints(vals24, 24)
rsrc = os.path.join(FMT, "raw24.pcm")
open(rsrc, "wb").write(rawd)
r = run(["-q", "-y", "--raw-pcm", "96000,24,1,be", rsrc, "-o", os.path.join(FMT, "raw24.fflx")])
r2 = run(["-q", "-y", "-d", os.path.join(FMT, "raw24.fflx")])
info = run(["-i", os.path.join(FMT, "raw24.fflx")]).stdout.decode()
check("raw PCM input (--raw-pcm), .raw output", r.returncode == 0 and r2.returncode == 0 and
      open(os.path.join(FMT, "raw24.raw"), "rb").read() == rawd and "raw PCM, big endian" in info, info + r.stderr.decode())
check("bad --raw-pcm rejected", run(["-q", "--raw-pcm", "48000,12,2", rsrc]).returncode == 2)

# tags from the source file
out = run(["-i", os.path.join(FMT, "aiff_i16.fflx")]).stdout.decode("utf-8", "replace")
check("tags: ID3v2 (UTF-16, picture) in AIFF wins over NAME; ANNO imported",
      "ID3 タイトル" in out and "Artist ID3" in out and "AIFF Name" not in out and "note" in out and "cover.jpg, JPEG" in out, out)
out = run(["-i", os.path.join(FMT, "caf_f32_le.fflx")]).stdout.decode("utf-8", "replace")
check("tags: CAF info chunk, channel bitmap", "CAF Title" in out and "CAF Artist" in out and "(FL FR)" in out, out)
id3w = os.path.join(FMT, "id3.wav")
wav(id3w, 1, 1, 44100, 16, ints(vals16[:2000], 16), post=chunk(b"id3 ", id3v2([(b"TALB", b"\x03" + "Ålbum ✓".encode()), (b"TXXX", b"\x00MOOD\0calm")], ver=4)))
run(["-q", "-y", id3w, "-o", os.path.join(FMT, "id3.fflx")])
out = run(["-i", os.path.join(FMT, "id3.fflx")]).stdout.decode("utf-8", "replace")
check("tags: ID3v2.4 chunk in WAV (UTF-8, TXXX)", "Ålbum ✓" in out and "MOOD" in out and "calm" in out, out)
run(["-q", "-y", "--no-source-tags", id3w, "-o", os.path.join(FMT, "id3n.fflx")])
check("tags: --no-source-tags", "Tags" not in run(["-i", os.path.join(FMT, "id3n.fflx")]).stdout.decode())

# cue sheet, text from files, export
cue_text = 'TITLE "アルバム"\r\nFILE "x.wav" WAVE\r\n  TRACK 01 AUDIO\r\n    TITLE "One"\r\n    INDEX 01 00:00:00\r\n  TRACK 02 AUDIO\r\n    TITLE "Two"\r\n    INDEX 01 00:00:10\r\n'
cue = os.path.join(FMT, "album.cue")
open(cue, "wb").write(b"\xef\xbb\xbf" + cue_text.encode())
note = os.path.join(FMT, "note.txt")
open(note, "wb").write("Café".encode("latin-1"))
csrc = os.path.join(WORK, "f32_sine_stereo.wav")
cenc = os.path.join(FMT, "cue.fflx")
r = run(["-q", "-y", "--cuesheet", cue, "--tag", "Comment=@" + note, "--tag", "Title=Exported", "--picture", pic, csrc, "-o", cenc])
out = run(["-i", cenc]).stdout.decode("utf-8", "replace")
check("cue sheet embedded, --tag KEY=@FILE (Latin-1 converted)", r.returncode == 0 and "Cuesheet" in out and "lines" in out and "Café" in out, out + r.stderr.decode())
for f in ("cue.cue", "cue.front.png"):
    if os.path.exists(os.path.join(FMT, f)):
        os.remove(os.path.join(FMT, f))
r = run(["-q", "--export-cue", "--export-pictures", cenc])
r2 = run(["-x", "Title", cenc])
xpic = os.path.join(FMT, "x.png")
r3 = run(["-q", "-y", "-x", "Cover Art (Front)=" + xpic, cenc])
check("export: --export-cue, --export-pictures, -x", r.returncode == 0 and r2.returncode == 0 and r3.returncode == 0 and
      open(os.path.join(FMT, "cue.cue"), "rb").read() == cue_text.encode() and
      open(os.path.join(FMT, "cue.front.png"), "rb").read() == open(pic, "rb").read() and
      r2.stdout.decode().strip() == "Exported" and open(xpic, "rb").read() == open(pic, "rb").read(),
      (r.stderr + r2.stderr + r3.stderr).decode())
check("export: missing tag fails", run(["-q", "-x", "Nope", cenc]).returncode == 1)

# ReplayGain 2.0 (EBU Tech 3341 case 1: 1 kHz stereo sine at -23 dBFS reads -23 LUFS)
def rg_tags(path):
    t = {}
    for line in run(["-i", path]).stdout.decode().splitlines():
        if "REPLAYGAIN_" in line:
            k, v = line.split(":", 1)
            t[k.strip()] = v.strip()
    return t


RG = os.path.join(WORK, "rg")
os.makedirs(RG, exist_ok=True)
amp = 10 ** (-23 / 20)
quiet = [amp * math.sin(2 * math.pi * 1000 * i / 48000) for i in range(48000 * 5) for _ in range(2)]
wav(os.path.join(RG, "quiet.wav"), 3, 2, 48000, 32, f32(quiet))
amp2 = 10 ** (-13 / 20)
loud = [int(32767 * amp2 * math.sin(2 * math.pi * 1000 * i / 44100)) for i in range(44100 * 3) for _ in range(2)]
wav(os.path.join(RG, "loud.wav"), 1, 2, 44100, 16, ints(loud, 16))
r = run(["-q", "-y", "--replaygain", "--album", os.path.join(RG, "quiet.wav"), os.path.join(RG, "loud.wav")])
tq, tl = rg_tags(os.path.join(RG, "quiet.fflx")), rg_tags(os.path.join(RG, "loud.fflx"))
def gain(t, k):
    return float(t.get(k, "nan dB").split()[0])
ok = r.returncode == 0 and abs(gain(tq, "REPLAYGAIN_TRACK_GAIN") - 5.0) < 0.05 and abs(gain(tl, "REPLAYGAIN_TRACK_GAIN") + 5.0) < 0.05
ok = ok and abs(float(tq.get("REPLAYGAIN_TRACK_PEAK", "0")) - amp) < 1e-3 and tq.get("REPLAYGAIN_ALBUM_GAIN") == tl.get("REPLAYGAIN_ALBUM_GAIN")
ok = ok and -5.0 < gain(tq, "REPLAYGAIN_ALBUM_GAIN") < 0
check("ReplayGain while encoding (track -23/-13 LUFS -> +5/-5 dB, album)", ok, str(tq) + str(tl) + r.stderr.decode())
run(["-q", "-e", "--remove-tag", "REPLAYGAIN_TRACK_GAIN", os.path.join(RG, "quiet.fflx")])
r = run(["-q", "-g", os.path.join(RG, "quiet.fflx")])
check("ReplayGain for existing files (-g)", r.returncode == 0 and abs(gain(rg_tags(os.path.join(RG, "quiet.fflx")), "REPLAYGAIN_TRACK_GAIN") - 5.0) < 0.05)

# partial decode
src = os.path.join(WORK, "f32_sine_stereo.wav")
penc = os.path.join(WORK, "f32_sine_stereo-1.fflx")
pcm = wav_samples(open(src, "rb").read())[4]
def part(args, a, b, pipe=False, raw=False):
    out = os.path.join(WORK, "part.out")
    if pipe:
        r = subprocess.run([FFX, "-q", "-d"] + args + ["-", "-o", "-"], stdin=open(penc, "rb"), capture_output=True)
        blob = r.stdout
    else:
        r = run(["-q", "-y", "-d"] + args + [penc, "-o", out])
        blob = open(out, "rb").read() if r.returncode == 0 else b""
    got = blob if raw else (wav_samples(blob) or (0, 0, 0, 0, None))[4]
    return r.returncode == 0 and got == pcm[a * 8:b * 8]
check("partial decode: --skip/--until samples", part(["--skip", "1000", "--until", "5000"], 1000, 5000))
check("partial decode: time, relative end, --raw", part(["--skip=0:00.1", "--until=+2000", "--raw"], 4800, 6800, raw=True))
check("partial decode: from the end, from a pipe", part(["--skip", "-1000"], N - 1000, N, pipe=True))
check("partial decode: seconds across frames", part(["--skip", "0.3s", "--until", "0.5s"], 14400, 24000))
r = run(["-q", "-y", "-d", "--skip", "100", "--until", "1100", os.path.join(FMT, "aiff_i16.fflx"), "-o", os.path.join(WORK, "part.wav")])
ws = wav_samples(open(os.path.join(WORK, "part.wav"), "rb").read()) if r.returncode == 0 else None
check("partial decode of AIFF -> little endian WAV", ws is not None and ws[4] == le_ints(vals16, 16)[400:4400])

# several inputs into a directory, --delete-source, timestamps kept
import shutil
D1, D2 = os.path.join(WORK, "d_in"), os.path.join(WORK, "d_out")
for d in (D1, D2):
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
for nm in ("a", "b"):
    shutil.copy(os.path.join(WORK, "i16_sine.wav"), os.path.join(D1, nm + ".wav"))
    os.utime(os.path.join(D1, nm + ".wav"), (1500000000, 1500000000))
r = run(["-q", "--delete-source", "-o", D2, os.path.join(D1, "a.wav"), os.path.join(D1, "b.wav")])
ok = r.returncode == 0 and sorted(os.listdir(D2)) == ["a.fflx", "b.fflx"] and os.listdir(D1) == []
ok = ok and all(abs(os.path.getmtime(os.path.join(D2, f)) - 1500000000) < 2 for f in ("a.fflx", "b.fflx"))
r2 = run(["-q", "-d", "-o", D1, os.path.join(D2, "a.fflx"), os.path.join(D2, "b.fflx")])
ok = ok and r2.returncode == 0 and open(os.path.join(D1, "a.wav"), "rb").read() == open(os.path.join(WORK, "i16_sine.wav"), "rb").read()
check("-o DIR with several inputs, --delete-source, modification time kept", ok, (r.stderr + r2.stderr).decode())

# format 1 files (FloatFlux 1.x) still decode, including damage handling
V1 = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data", "format1.ffx")
def v1_wav():
    d = b"".join(struct.pack("<h", int(20000 * math.sin(i * 0.05 + c)) + ((i * 7919 + c * 31) % 17 - 8)) for i in range(8 * 1024 + 300) for c in range(2))
    body = b"WAVE" + b"fmt " + struct.pack("<I", 16) + struct.pack("<HHIIHH", 1, 2, 44100, 44100 * 4, 4, 16) + b"data" + struct.pack("<I", len(d)) + d
    return b"RIFF" + struct.pack("<I", len(body)) + body
v1ref = v1_wav()
r = subprocess.run([FFX, "-q", "-d", V1, "-o", "-"], capture_output=True)
check("format 1 file: decodes, MD5 verified", r.returncode == 0 and r.stdout == v1ref and "format 1" in run(["-i", V1]).stdout.decode())
v1 = open(V1, "rb").read()
_, v1offs = frame_offsets(v1)
bad = bytearray(v1); bad[v1offs[3] + 1] ^= 0x55
r = subprocess.run([FFX, "-q", "-d", "-", "-o", "-"], input=bytes(bad), capture_output=True)
exp = bytearray(v1ref); exp[44 + 3 * 4096:44 + 4 * 4096] = bytes(4096)
check("format 1 file: damaged header resync (pipe)", r.returncode == 1 and r.stdout == bytes(exp), r.stderr.decode())

print(f"\n{len(cases)} cases, {failures} failures")
sys.exit(1 if failures else 0)
