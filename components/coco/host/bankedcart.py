#!/usr/bin/env python3
"""Banked Program Paks: made cartridges and their check against coco_host.

  bankedcart.py make <dir>            write the fixtures
  bankedcart.py test <coco_host>      make them in a temporary folder and
                                      check the CoCo 2 and the CoCo 3

Every 16 KB bank starts with the same program (so switching banks under it
changes nothing) and holds its own marker ($40 + bank) at $C100. The
program writes 2 to $FF40 (a banked pak's bank register), then copies the
marker it sees to $3F00 and the text screen's corner. A banked pak gives
$42; a plain 16 KB pak (no register) $40; a file over 32 KB that isn't
16 KB banks is refused.
"""
import os
import subprocess
import sys
import tempfile

CODE = bytes([0x1A, 0x50,              # C000 ORCC #$50
              0x86, 0x02,              # C002 LDA #2
              0xB7, 0xFF, 0x40,        # C004 STA $FF40
              0xB6, 0xC1, 0x00,        # C007 LDA $C100
              0xB7, 0x3F, 0x00,        # C00A STA $3F00
              0xB7, 0x04, 0x00,        # C00D STA $0400
              0x20, 0xFE])             # C010 BRA *


def pak(size):
    rom = bytearray(b"\xFF" * size)
    for b in range(size // 0x4000):
        rom[b * 0x4000:b * 0x4000 + len(CODE)] = CODE
        rom[b * 0x4000 + 0x100] = 0x40 + b
    return bytes(rom)


def make(out):
    os.makedirs(out, exist_ok=True)
    for name, data in (("banked64.rom", pak(65536)), ("banked256.rom", pak(262144)),
                       ("plain16.rom", pak(16384)), ("odd40.rom", bytes(40000))):
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)


def test(host):
    bad = 0
    expect = {"banked64.rom": 0x42, "banked256.rom": 0x42, "plain16.rom": 0x40, "odd40.rom": None}
    with tempfile.TemporaryDirectory() as tmp:
        make(tmp)
        script = os.path.join(tmp, "s.txt")
        with open(script, "w") as f:
            f.write("250 peek 3F00\n")
        for model in ("2", "3"):
            for name, want in expect.items():
                env = dict(os.environ, COCO_CART=os.path.join(tmp, name), COCO_SCRIPT=script)
                p = subprocess.run([host, model, "260"], env=env, capture_output=True, text=True, timeout=120,
                                   cwd=os.path.dirname(os.path.abspath(host)) + "/..")
                out = p.stdout + p.stderr
                got = None
                for line in out.splitlines():
                    if "$3F00 = $" in line:
                        got = int(line.split("$")[-1], 16)
                if want is None:
                    ok = "banked Program Paks are 16 KB banks" in out
                    label = f"CoCo {model}: {name} refused"
                else:
                    ok = got == want
                    label = f"CoCo {model}: {name} gives ${want:02X}"
                print(("OK   " if ok else "BAD  ") + label + ("" if ok else f" (got {got})"))
                bad += not ok
    print(f"{bad} BAD")
    return bad == 0


def main(argv):
    if len(argv) == 3 and argv[1] == "make":
        make(argv[2])
        return 0
    if len(argv) == 3 and argv[1] == "test":
        return 0 if test(argv[2]) else 1
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
