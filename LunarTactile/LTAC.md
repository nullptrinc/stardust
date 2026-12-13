# LTAC 1.0

LunarTactile 1.3 loads a haptic score by system name or filesystem path.
Use a bare name for a system track and an absolute path for a custom file.
The loader searches `/private/system/FocusTactile/CoreSync/Multimedia/Ringtones`
then `/usr/share/stardust/tactile` for general effects. See the
[ringtone player](../FocusMultimedia/README.md) for paired WAV playback.

```sh
ltac list
ltac compile song.ahap -o song.ltac --duration-ms 15000
ltac verify ./song.ltac
ltac inspect ringtone
ltac play tribute
ltac dump tribute > score.json
ltac compile score.json -o copy.ltac
```

The compiler accepts the SDK's AHAP subset and LunarTactile JSON. The duration
option preserves a trailing rest. Dump returns normalized JSON with quantized
values. Exporting through JSON removes unknown extensions and AHAP metadata.
The default ringtone and tribute tracks use Mix. Append -notes or -phrase to
select another arrangement. The library also contains rhythm and glide.

## Binary layout

All numbers are little endian. Offsets are absolute from the beginning of the file.
All reserved fields and padding bytes are zero.

| Offset | Type | Field |
|---|---|---|
| 0 | 4 bytes | ASCII LTAC |
| 4 | u8, u8 | Major 1, minor 0 |
| 6 | u16 | Flags 0 |
| 8 | u64 | File length in bytes |
| 16 | u64 | Duration in ns |
| 24 | u64 | Block count including index |
| 32 | u64 | Index block offset |
| 40 | u32 | Reserved |
| 44 | u32 | File CRC32C |

Each block begins with type u16, flags u16, CRC32C u32 and payload length u64.
After the payload, pad to the next multiple of eight bytes. Bit 0 marks a
critical block. Reject unknown critical types and any other flag bits.
Validate and skip unknown optional types.

Use reflected CRC32C with polynomial 0x82f63b78, initial and final XOR
0xffffffff. The check value for ASCII 123456789 is 0xe3069283. Compute each
block CRC over its header and payload excluding padding, with its own CRC
field zeroed. Then compute the file CRC over all bytes including stored block
CRCs and padding with only the file CRC field zeroed. CRC detects corruption
and provides no authentication.

| Type | Payload in wire order |
|---|---|
| 0x02 | Profile u64, 1 for dry+ |
| 0x10, 0x11 | Kick or continuous. Start ns u64, duration ns u64, Hz × 128 u16, intensity × 65535 u16, reserved u32 |
| 0x20, 0x21 | Intensity multiplier or frequency offset in Hz. Count u64 followed by points of time ns u64, signed Q16.16 i32 and reserved u32 |
| 0xf0 | Count u64 followed by one pair of start ns u64 and event block offset u64 per event |

Write one profile, at least one event in nondecreasing start order, at most
one curve of each kind and exactly one final index. Curves use strictly
increasing absolute times and linear interpolation. Hold the nearest value
outside the curve. Index entries must match the order and offsets on disk.

## Current playback limits

The SDK checks the complete file before preparing the motor. Version 1.3
accepts whole milliseconds, up to 60 seconds, 1 MiB, 2048 blocks, 1024 events
and 1024 points per curve. Kicks last 30 ms. Continuous events last 30–5000 ms.
Effective frequency must stay within 100–300 Hz.

FocusTactile builds up to 16 Constellation requests on a common monotonic
timeline. Each part spans up to 5 seconds including the initial rest in the
first part. Cuts require at least 100 ms of silence. Each part must fit 64
events, 64 points per curve including interpolated endpoints, 20 seconds of
summed event durations and 6000 bytes of JSON. Dense scores may be rejected.
Live adjustments apply to the currently playing part. The broker still
receives prepared JSON requests. LTAC 1.0 contains no DSP program or audio.
