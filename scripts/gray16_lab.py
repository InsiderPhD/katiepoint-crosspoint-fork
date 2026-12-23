#!/usr/bin/env python3
"""Mac side of the X4 Pro 16-level text bench (src/platform/Gray16Lab.cpp).

Sends waveform recipes over serial, photographs the patch grid and measures it.
Needs pyserial, numpy and Pillow, and a camera helper that reads "path frames"
lines on stdin and writes a 16-bit PPM: swiftc -O scripts/gray16_lab_camera.swift.

A waveform row is a list of (drive, frames): "K" toward black, "W" toward white,
"-" none. Rows are lined up on their last frame: pixels that finish at different
times pull their neighbours (freeink-sdk lut/Uc8179Gray16TextLuts.h).
"""
import re
import subprocess
import time

import numpy as np

W, H = 800, 480
GRID_X0, GRID_Y0, PATCH_W, PATCH_H, GAP_X, GAP_Y = 70, 55, 150, 85, 20, 10
FID = [(35, 28), (W - 35, 28), (W - 35, H - 28), (35, H - 28)]  # marker centres, panel coordinates
LEVEL = {"-": 0, "K": 1, "W": 2}
TABLE_OF_CODE = {0: 4, 1: 2, 2: 3, 3: 1}  # code = DTM1 * 2 + DTM2 -> index from 0x20
REG_200HZ = "30010F"
REG_PASS2 = "30010F" + "01050717" + "3A1E03"  # jpirnay's pass 2: 200 Hz, VDL 8.4 V


def encode(row, total):
    used = sum(n for _, n in row)
    assert used <= total, (row, total)
    row = [("-", total - used)] + list(row) if used < total else list(row)
    phases = []
    for drive, n in row:
        while n > 0:
            phases.append((LEVEL[drive], min(n, 255)))
            n -= 255
    out = bytearray()
    for i in range(0, len(phases), 4):
        group = phases[i:i + 4] + [(0, 0)] * (4 - len(phases[i:i + 4]))
        out.append(sum(l << (6 - 2 * k) for k, (l, _) in enumerate(group)))
        out += bytes(n for _, n in group)
        out.append(1)
    assert len(out) <= 42
    return bytes(out)


def net(row):
    """Frames toward black minus frames toward white."""
    return sum(n if d == "K" else -n if d == "W" else 0 for d, n in row)


class Lab:
    def __init__(self, port="/dev/cu.usbmodem1101"):
        import serial
        self.s = serial.Serial(port, 115200, timeout=0.2)
        self.log = []

    def wait(self, pattern, timeout, nudges=True):
        end, buf = time.time() + timeout, b""
        nudge = time.time() + 1
        while time.time() < end:
            buf += self.s.readline()
            if nudges and time.time() > nudge:  # USB CDC can sit on a short reply until more traffic; the bench answers ERR empty
                self.s.write(b"\n")
                nudge = time.time() + 1
            if buf.endswith(b"\n"):
                line = buf.decode("utf8", "replace").strip()
                buf = b""
                if line == "G16LAB ERR empty":
                    continue
                self.log.append(line)
                if re.search(pattern, line):
                    return line
        raise TimeoutError(f"{pattern}; last lines: {self.log[-5:]}")

    def enter(self):
        self.s.write(b"\nEXIT\n")  # leave a session an earlier script abandoned
        time.sleep(1.5)
        self.s.reset_input_buffer()
        self.s.write(b"CMD:G16LAB\n")
        self.wait("G16LAB READY", 10)

    def cmd(self, text, timeout=15):
        self.s.write(text.encode() + b"\n")
        line = self.wait(r"^G16LAB (OK|ERR)", timeout)
        if "ERR" in line:
            raise RuntimeError(f"{text[:60]} -> {line}")
        return line

    def exit(self):
        self.s.write(b"EXIT\n")
        self.wait("G16LAB BYE", 10)

    def frame(self, f, rows, code, registers=REG_200HZ, hold=False, total=None):
        """rows: {code: row}; code: function (shown level, next level) -> 0..3."""
        total = total or max(sum(n for _, n in r) for r in rows.values())
        self.cmd(f"ROW {f} 0 {encode([], total).hex()}")
        for c, t in TABLE_OF_CODE.items():
            self.cmd(f"ROW {f} {t} {encode(rows.get(c, []), total).hex()}")
        self.cmd(f"REG {f} {registers}".strip())
        packed = bytearray(64)
        for old in range(16):
            for new in range(16):
                i = old * 16 + new
                packed[i >> 2] |= code(old, new) << (6 - 2 * (i & 3))
        self.cmd(f"MAP {f} {packed.hex()}")
        self.cmd(f"HOLD {f} {int(hold)}")

    def cells(self, levels, page=0, marker=15):
        self.cmd("CELLS " + "".join(f"{v:x}" for v in list(levels) + [page, marker]))

    def page(self, levels):
        """The next page: a 480x800 array of levels 0..15, panel-native rows."""
        v = np.asarray(levels, np.uint8)
        assert v.shape == (H, W) and v.max() < 16
        raw = (v[:, 0::2] << 4 | v[:, 1::2]).tobytes()
        for _ in range(4):
            self.s.reset_input_buffer()
            self.s.write(b"RAW\n")
            self.wait("G16LAB SEND", 10, nudges=False)
            for i in range(0, len(raw), 64):  # the reader's USB buffer is 256 bytes, and it drops what does not fit
                self.s.write(raw[i:i + 64])
                self.s.flush()
                time.sleep(0.001)
            if "OK" in self.wait("^G16LAB (OK|ERR)", 10, nudges=False):
                return
        raise RuntimeError("page transfer kept losing bytes")

    def go(self):
        """Milliseconds per frame, the last with the power-off."""
        return [int(v) for v in self.cmd("GO", 40).split("ms:")[1].split()]


class Camera:
    def __init__(self, helper, name="iPhone Camera"):
        self.p = subprocess.Popen([helper, name], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True)
        while "lockable" not in (line := self.p.stdout.readline()):
            if not line or line.startswith("ERR"):
                raise RuntimeError(f"camera: {line}")

    def shoot(self, path, frames=20):
        self.p.stdin.write(f"{path} {frames}\n")
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        if not line.startswith("OK"):
            raise RuntimeError(f"camera: {line}")
        return load(path)

    def close(self):
        self.p.stdin.close()
        self.p.wait(10)


def load(path):
    raw = open(path, "rb").read()
    m = re.match(rb"P6\n(\d+) (\d+)\n65535\n", raw)
    w, h = int(m[1]), int(m[2])
    return np.frombuffer(raw, ">u2", w * h * 3, m.end()).reshape(h, w, 3).astype(np.float32) / 65535


def homography(src, dst):
    a = []
    for (x, y), (u, v) in zip(src, dst):
        a += [[x, y, 1, 0, 0, 0, -u * x, -u * y, -u], [0, 0, 0, x, y, 1, -v * x, -v * y, -v]]
    return np.linalg.svd(np.array(a, float))[2][-1].reshape(3, 3)


def warp(img, h):
    """The green channel resampled onto the 800x480 panel."""
    ys, xs = np.mgrid[0:H, 0:W]
    p = h @ np.stack([xs.ravel(), ys.ravel(), np.ones(W * H)])
    u, v = p[0] / p[2], p[1] / p[2]
    x0 = np.clip(u.astype(int), 0, img.shape[1] - 2)
    y0 = np.clip(v.astype(int), 0, img.shape[0] - 2)
    fx, fy = u - x0, v - y0
    g = img[..., 1]
    return ((g[y0, x0] * (1 - fx) + g[y0, x0 + 1] * fx) * (1 - fy)
            + (g[y0 + 1, x0] * (1 - fx) + g[y0 + 1, x0 + 1] * fx) * fy).reshape(H, W)


def patches(panel, inset=22):
    """Median of each patch, and the white gap beside it, both 4x4."""
    v, white = np.zeros(16), np.zeros(16)
    for i in range(16):
        x = GRID_X0 + (i % 4) * (PATCH_W + GAP_X)
        y = GRID_Y0 + (i // 4) * (PATCH_H + GAP_Y)
        v[i] = np.median(panel[y + inset:y + PATCH_H - inset, x + inset:x + PATCH_W - inset])
        white[i] = (np.median(panel[y + inset:y + PATCH_H - inset, x - 13:x - 7])
                    + np.median(panel[y + inset:y + PATCH_H - inset, x + PATCH_W + 7:x + PATCH_W + 13])) / 2
    return v, white
