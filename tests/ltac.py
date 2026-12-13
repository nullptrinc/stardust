# SPDX-License-Identifier: MIT
import struct
import subprocess
import sys
import wave
from pathlib import Path
from tempfile import TemporaryDirectory

exe, library = sys.argv[1:]


def run(*args, error=None):
    p = subprocess.run([exe, *args], capture_output=True)
    if error is None:
        assert p.returncode == 0, (args, p.stderr)
    else:
        assert p.returncode == 1 and error in p.stderr, (args, p.stderr)
    return p.stdout


def crc(data):
    v = 0xffffffff
    for b in data:
        v ^= b
        for _ in range(8):
            v = (v >> 1) ^ (0x82f63b78 if v & 1 else 0)
    return v ^ 0xffffffff


def u64(data, at):
    return struct.unpack_from('<Q', data, at)[0]


def fix(data, pos=0):
    field = pos + 4 if pos else 44
    end = pos + 16 + u64(data, pos + 8) if pos else len(data)
    struct.pack_into('<I', data, field, 0)
    struct.pack_into('<I', data, field, crc(data[pos:end]))


assert crc(b'123456789') == 0xe3069283
with TemporaryDirectory() as tmp:
    source, output = (Path(tmp) / s for s in ('score.json', 'test.ltac'))
    assets = sorted(Path(library).glob('*.ltac'))
    assert len(assets) >= 8
    for asset in assets:
        run('verify', asset)
        source.write_bytes(run('dump', asset, '--json'))
        run('compile', source, '-o', output)
        assert asset.read_bytes() == output.read_bytes(), asset
        data = bytearray(output.read_bytes())
        pos = 48
        for _ in range(u64(data, 24)):
            fix(data, pos)
            pos += (16 + u64(data, pos + 8) + 7) & ~7
        fix(data)
        assert pos == len(data) and data == output.read_bytes()

    base = (Path(library) / 'ringtone.ltac').read_bytes()
    assert u64(base, 16) == 15_000_000_000
    data = bytearray(base)
    data[64] ^= 1
    output.write_bytes(data)
    run('verify', output, error=b'CRC32C')
    fix(data)
    output.write_bytes(data)
    run('verify', output, error=b'block 0 CRC32C')
    data = bytearray(base)
    struct.pack_into('<Q', data, 56, 2**64 - 1)
    fix(data)
    output.write_bytes(data)
    run('verify', output, error=b'length')
    data = bytearray(base)
    idx = u64(data, 32)
    data[idx + 32] ^= 8
    fix(data, idx)
    fix(data)
    output.write_bytes(data)
    run('verify', output, error=b'index mismatch')
    data = bytearray(base)
    pos = 48
    while struct.unpack_from('<H', data, pos)[0] != 0x20:
        pos += 16 + u64(data, pos + 8)
    for flags in (1, 0):
        struct.pack_into('<HH', data, pos, 0xabcd, flags)
        fix(data, pos)
        fix(data)
        output.write_bytes(data)
        run('verify', output, error=b'critical' if flags else None)

# Check the actual PCM frame count, including any silence at the end.
sounds = Path(library).parents[1] / 'FocusMultimedia' / 'Ringtones'
for name in ('ringtone', 'tribute'):
    with wave.open(str(sounds / (name + '.wav'))) as wav:
        assert wav.getparams()[:3] == (2, 2, 48000)
        for suffix in ('', '-notes', '-phrase'):
            data = (Path(library) / (name + suffix + '.ltac')).read_bytes()
            assert u64(data, 16) * wav.getframerate() == wav.getnframes() * 1_000_000_000
