#!/usr/bin/env python3
"""
Audio loopback test for an LP1 running pusalp1 (pusa mode).

Needs a cable from the main OUT to the main IN. pusalp1 is put in wet-only mode
for the test (the dry input would otherwise feed straight back to the output
through the cable), plays its built-in drum machine, and records the TCP audio
stream, which carries the digital output and the digitised input sample by
sample. The input must then be a delayed, scaled copy of the output:

  - noise floor and no feedback   input level with nothing playing
  - output path works             output has signal while the drums play
  - input path works              coherence: the input is a linear function of
                                  the output (per channel)
  - round trip                    from the phase slope, in samples/ms
  - response                      gain at 1 kHz, flatness, low-frequency corner
  - no clipping                   no sample at full scale on the input

wet_only is set by writing lp1-config.json.NEW next to the config, the same
path the LP1 app uses; pusalp1 applies it live. The original setting is put
back afterwards, also on failure.

  tools/loopback-test.py [HOST]       # default: find the LP1 by broadcast

Standard library + numpy. Uses ssh root@HOST for the config switch.
"""

import json
import socket
import subprocess
import sys
import time

import numpy as np

CONTROL_PORT = 5667
STREAM_PORT = 5668
RATE = 48000
LP1_DIR = "/data/LP1"
FULL_SCALE = 2 ** 23

# Pass thresholds.
MIN_OUT_PEAK_DBFS = -50.0  # the drums must actually reach the output (peak:
                           # drum hits are sparse, so their RMS is low)
MIN_COHERENCE = 0.99      # share of the input that is a linear function of the
                          # output, power-weighted over COH_LO..COH_HI Hz
COH_LO_HZ, COH_HI_HZ = 40, 16000
MAX_FLAT_DB = 1.0         # 500 Hz - 15 kHz within this of the 1 kHz gain
# The loop rolls off below ~120 Hz on the first unit measured (2026-12-02,
# unified OS): not the software (pusalp1's DC blocker sits at ~0.23 Hz), so
# most likely analog coupling. Not judged until there is a reference: set this
# to what a known-good unit measures, and the corner must stay within 25%.
BASELINE_LOW_CORNER_HZ = None
MAX_LAG_MS = 5.0          # round trip through DAC + ADC (measured ~0.8 ms)
MAX_IDLE_DBFS = -50.0     # with nothing playing: noise only, no feedback
CLIP_LEVEL = FULL_SCALE - 2


def find_lp1(timeout=1.0):
    for bcast in ("192.168.1.255", "169.254.255.255"):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.settimeout(timeout)
        try:
            s.sendto(b"<query>id</query>\x00", (bcast, CONTROL_PORT))
            data, addr = s.recvfrom(16384)
            if b"LP1" in data:
                print("found:", data.decode(errors="ignore").strip("\x00 "))
                return addr[0]
        except OSError:
            pass
        finally:
            s.close()
    return None


def command(host, cmd):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.sendto(f"<command>{cmd}</command>".encode() + b"\x00", (host, CONTROL_PORT))
    s.close()


def ssh(host, script, data=None):
    r = subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
                        f"root@{host}", script],
                       input=data, capture_output=True, text=True, timeout=30)
    if r.returncode != 0:
        raise RuntimeError(f"ssh failed: {r.stderr.strip()}")
    return r.stdout


def get_config_text(host):
    return ssh(host, f"cat {LP1_DIR}/lp1-config.json")


def get_config(host):
    return json.loads(get_config_text(host))


def ones_add(a, b):
    """16-bit ones'-complement addition (end-around carry)."""
    s = (a & 0xffff) + (b & 0xffff)
    return (s & 0xffff) + (s >> 16)


def to_short(v):
    return v - 0x10000 if v & 0x8000 else v


def with_wet_only(cfg, value):
    """
    cfg with wet_only changed and its checksum kept valid. The config struct is
    checked with a ones'-complement sum over all its 16-bit words (flash_chksum)
    and a mismatch makes pusalp1 fall back to the DEFAULT config. wet_only is
    one short, so the stored checksum has to move by minus the same delta.
    """
    delta = (value - cfg["wet_only"]) & 0xffff
    new = dict(cfg)
    new["wet_only"] = value
    new["checksum"] = to_short(ones_add(cfg["checksum"], (~delta) & 0xffff))
    return new


def apply_config_text(host, text):
    """Hand pusalp1 a whole config the way the LP1 app does; wait for it."""
    ssh(host, f"cat > {LP1_DIR}/lp1-config.json.NEW.tmp && "
              f"mv {LP1_DIR}/lp1-config.json.NEW.tmp {LP1_DIR}/lp1-config.json.NEW",
        data=text)
    for _ in range(40):
        time.sleep(0.25)
        if "NEW" not in ssh(host, f"ls {LP1_DIR}/lp1-config.json.NEW 2>/dev/null; true"):
            time.sleep(0.5)
            return get_config(host)
    raise RuntimeError("pusalp1 did not pick up lp1-config.json.NEW")


def differences(a, b, ignore=()):
    """Settings that differ, ignoring keys pusalp1 adds (absent from a)."""
    return sorted(k for k in a if k not in ignore and a.get(k) != b.get(k))


def set_wet_only(host, original_cfg, value):
    want = with_wet_only(original_cfg, value)
    got = apply_config_text(host, json.dumps(want, indent=2))
    diff = differences(original_cfg, got, ignore=("wet_only", "checksum"))
    if got.get("wet_only") != value or diff:
        raise RuntimeError(f"config not applied cleanly (wet_only={got.get('wet_only')}, "
                           f"other settings changed: {diff[:8]})")


def restore_config(host, original_text, original_cfg):
    got = apply_config_text(host, original_text)
    diff = differences(original_cfg, got)
    if diff:
        raise RuntimeError(f"RESTORE FAILED, settings differ: {diff}. "
                           f"Original saved in the backup; restore by hand.")


class Stream:
    """The pusalp1 TCP stream: per sample 1 flag byte, in L/R, out L/R (24-bit
    little endian), then L/R for every track whose flag bit is set."""

    def __init__(self, host):
        self.sock = socket.create_connection((host, STREAM_PORT), timeout=5)
        self.buf = b""

    def read(self, seconds):
        need = int(seconds * RATE)
        ins, outs = [], []
        while len(ins) < need:
            chunk = self.sock.recv(1 << 16)
            if not chunk:
                raise RuntimeError("audio stream closed")
            self.buf += chunk
            b, off, n = self.buf, 0, len(self.buf)
            while True:
                if off + 13 > n:
                    break
                flags = b[off]
                size = 13 + 6 * bin(flags).count("1")
                if off + size > n:
                    break
                ins.append(b[off + 1:off + 7])
                outs.append(b[off + 7:off + 13])
                off += size
            self.buf = b[off:]
        return decode(ins[:need]), decode(outs[:need])

    def drain(self, seconds):
        self.read(seconds)

    def close(self):
        self.sock.close()


def decode(frames):
    raw = np.frombuffer(b"".join(frames), dtype=np.uint8).reshape(-1, 2, 3)
    v = raw[..., 0].astype(np.int32) | (raw[..., 1].astype(np.int32) << 8) | \
        (raw[..., 2].astype(np.int32) << 16)
    v = np.where(v & 0x800000, v - 0x1000000, v)
    return v  # shape (n, 2)


def peak_dbfs(x):
    return 20 * np.log10(max(int(np.max(np.abs(x))), 1) / FULL_SCALE)


def dbfs(x):
    rms = np.sqrt(np.mean(np.square(x.astype(np.float64))))
    return 20 * np.log10(max(rms, 1e-9) / FULL_SCALE)


def cross_spectra(x, y, nper=8192):
    """Welch-averaged auto and cross spectra: Hann window, 50% overlap."""
    x = np.asarray(x, np.float64)
    y = np.asarray(y, np.float64)
    w = np.hanning(nper)
    sxx = syy = sxy = 0
    nseg = 0
    for s in range(0, len(x) - nper + 1, nper // 2):
        X = np.fft.rfft((x[s:s + nper] - x[s:s + nper].mean()) * w)
        Y = np.fft.rfft((y[s:s + nper] - y[s:s + nper].mean()) * w)
        sxx = sxx + np.abs(X) ** 2
        syy = syy + np.abs(Y) ** 2
        sxy = sxy + np.conj(X) * Y
        nseg += 1
    return np.fft.rfftfreq(nper, 1 / RATE), sxx / nseg, syy / nseg, sxy / nseg


def loop_response(out, inp):
    """
    The loop as a linear system, output -> input. Coherence is the share of
    the input, per frequency, that is a linear function of the output: 1 for a
    working DAC -> cable -> ADC path whatever its filtering and delay; it
    drops with noise, distortion, dropouts and timing slips, and is ~0 for a
    dead channel. H is the transfer function. The round trip comes from the
    phase slope between 1 and 10 kHz, which the low-frequency roll-off does not
    bend (a plain cross-correlation peak is pulled around by the kick drum).
    """
    f, sxx, syy, sxy = cross_spectra(out, inp)
    coh = np.abs(sxy) ** 2 / (sxx * syy + 1e-30)
    H = sxy / (sxx + 1e-30)
    gain = 20 * np.log10(np.abs(H) + 1e-30)
    band = (f >= COH_LO_HZ) & (f <= COH_HI_HZ)
    wcoh = float(np.sum(coh[band] * sxx[band]) / np.sum(sxx[band]))
    m = (f >= 1000) & (f <= 10000) & (coh > 0.9)
    delay = float("nan")
    if m.sum() > 8:
        slope = np.polyfit(2 * np.pi * f[m], np.unwrap(np.angle(H[m])), 1)[0]
        delay = -slope * RATE
    at = lambda hz: float(gain[np.argmin(np.abs(f - hz))])
    mid = at(1000)
    flat = [at(hz) - mid for hz in (500, 2000, 5000, 10000, 15000)]
    # Low corner: the lowest frequency still within 3 dB of midband.
    k = np.argmin(np.abs(f - 1000))
    while k > 1 and gain[k - 1] >= mid - 3:
        k -= 1
    return dict(wcoh=wcoh, delay=delay, mid=mid, flat=flat, low3db=float(f[k]),
                at50=at(50) - mid)


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else find_lp1()
    if not host:
        sys.exit("no LP1 found")

    original_text = get_config_text(host)
    original_cfg = json.loads(original_text)
    backup = f"lp1-config.json.{host}.{time.strftime('%Y%m%d-%H%M%S')}"
    with open(backup, "w") as f:
        f.write(original_text)
    print(f"config saved to {backup}; wet_only is {original_cfg.get('wet_only')}")
    results, ok = [], True
    stream = None
    changed = original_cfg.get("wet_only") != 1
    try:
        if changed:
            print("setting wet_only=1 for the test")
            set_wet_only(host, original_cfg, 1)
        stream = Stream(host)
        stream.drain(0.5)

        idle_in, idle_out = stream.read(2.0)
        command(host, "Drums Start")
        stream.drain(0.5)
        play_in, play_out = stream.read(8.0)   # two 4 s drum patterns
        command(host, "Drums Stop")
        stream.drain(1.0)
        after_in, _ = stream.read(1.0)

        def check(name, passed, detail):
            nonlocal ok
            ok &= passed
            results.append(f"  {'PASS' if passed else 'FAIL'}  {name:28s} {detail}")

        for ch, label in ((0, "left"), (1, "right")):
            idle = dbfs(idle_in[:, ch])
            out_lvl = dbfs(play_out[:, ch])
            in_lvl = dbfs(play_in[:, ch])
            after = dbfs(after_in[:, ch])
            check(f"{label}: idle input", idle < MAX_IDLE_DBFS, f"{idle:6.1f} dBFS")
            out_pk = peak_dbfs(play_out[:, ch])
            check(f"{label}: output level", out_pk > MIN_OUT_PEAK_DBFS,
                  f"peak {out_pk:6.1f} dBFS, rms {out_lvl:6.1f} dBFS")
            if out_pk <= MIN_OUT_PEAK_DBFS:
                continue
            r = loop_response(play_out[:, ch], play_in[:, ch])
            check(f"{label}: input follows output", r["wcoh"] >= MIN_COHERENCE,
                  f"coherence {r['wcoh']:.4f} ({COH_LO_HZ} Hz-{COH_HI_HZ // 1000} kHz; "
                  f"input {in_lvl:.1f} dBFS)")
            check(f"{label}: round trip", 0 < r["delay"] * 1000 / RATE <= MAX_LAG_MS,
                  f"{r['delay']:.1f} samples = {r['delay'] * 1000 / RATE:.2f} ms")
            worst = max(r["flat"], key=abs)
            check(f"{label}: flat 500 Hz-15 kHz", abs(worst) <= MAX_FLAT_DB,
                  f"worst {worst:+.2f} dB from 1 kHz")
            results.append(f"        {label}: loop gain at 1 kHz {r['mid']:+.2f} dB")
            corner = f"-3 dB at {r['low3db']:.0f} Hz ({r['at50']:+.1f} dB at 50 Hz)"
            if BASELINE_LOW_CORNER_HZ:
                check(f"{label}: low-frequency corner",
                      abs(r["low3db"] / BASELINE_LOW_CORNER_HZ - 1) <= 0.25,
                      f"{corner}; baseline {BASELINE_LOW_CORNER_HZ} Hz")
            else:
                results.append(f"        {label}: low end {corner} - not judged, no baseline")
            peak = int(np.max(np.abs(play_in[:, ch])))
            check(f"{label}: input not clipping", peak < CLIP_LEVEL,
                  f"peak {20 * np.log10(peak / FULL_SCALE + 1e-12):.1f} dBFS")
            check(f"{label}: quiet after stop", after < MAX_IDLE_DBFS,
                  f"{after:6.1f} dBFS (no feedback ring-on)")

    finally:
        try:
            command(host, "Drums Stop")
        except OSError:
            pass
        if stream:
            stream.close()
        if changed:
            restore_config(host, original_text, original_cfg)
            print("original config restored and verified")

    print("\n".join(results))
    print("RESULT:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
