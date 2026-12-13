# LunarTactile

LunarTactile provides a Qt 6 C++ library and a QML module embedded in Stardust.
Apps need `system.haptics.control` in the Cosmic manifest. The privileged
Constellation service owns the hardware, calibration and prepared samples.

## System library

Use `FocusTactile.play("tribute")` and `FocusTactile.stop()` from QML.
For scheduled playback, call `player.load("ringtone")`, then `prepare()`
and `playAt()` after the prepared signal. Use `player.pattern.saveLtac(path)`
to export a pattern. See [LTAC 1.0](LTAC.md) for CLI usage and binary layout.

## QML

Stardust registers the module on startup. A short feedback effect needs one call.

```qml
import Stardust 1.0
import LunarTactile 1.0

Window {
    Container {
        onClicked: FocusTactile.tap(0.7, 201)
    }
}
```

The arguments are intensity (0 to 1) and frequency in Hz. Both are optional.
`FocusTactile.available` follows the service's RTP capability. A call can
still fail if an app lacks permission. A separate Qt host should call
`registerFocusTactileTypes()` before creating its QQmlEngine.

A player owns its pattern. This example builds it once and reuses it.

```qml
import Stardust 1.0
import LunarTactile 1.0

Window {
    property FocusTactilePlayer confirm: FocusTactilePlayer {
        onFailed: function(code, detail) { console.warn(code, detail) }
    }
    Container {
        onClicked: {
            if (confirm.state === FocusTactilePlayer.Idle) {
                confirm.pattern.clear()
                confirm.pattern.kick(0, 0.6, 197)
                confirm.pattern.continuous(55, 120, 0.55, 205)
                confirm.pattern.intensityAt(0, 1)
                confirm.pattern.intensityAt(175, 0.4)
                confirm.pattern.frequencyOffsetAt(0, -4)
                confirm.pattern.frequencyOffsetAt(120, 0)
            }
            confirm.play()
        }
    }
}
```

## C++

Use a Qt event loop and keep the player alive. This example prepares the
score explicitly. A UI can call play at a later interaction instead.

```cpp
#include <LunarTactile/FocusTactile.h>
#include <QCoreApplication>
#include <QTimer>

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    FocusTactilePlayer player;
    player.pattern()->kick(0, 0.7, 197);
    player.pattern()->kick(80, 0.4, 205);
    QObject::connect(&player, &FocusTactilePlayer::prepared,
                     &player, &FocusTactilePlayer::play);
    QObject::connect(&player, &FocusTactilePlayer::finished, &app, &QCoreApplication::quit);
    QObject::connect(&player, &FocusTactilePlayer::interrupted, &app, &QCoreApplication::quit);
    QObject::connect(&player, &FocusTactilePlayer::failed, &app, [&] { app.exit(1); });
    QTimer::singleShot(0, &player, [&] { player.prepare(); });
    return app.exec();
}
```

```sh
c++ -std=c++20 -fPIC confirm.cpp -o confirm $(pkg-config --cflags --libs LunarTactile)
```

Meson installs the public header, static library and pkg-config file.
The Yocto SDK needs stardust-dev and stardust-staticdev plus the Qt and
Constellation development dependencies.

## Playback contract

- `kick(atMs, intensity, hz)` adds a 30 ms transient. `continuous(atMs,
  durationMs, intensity, hz)` accepts durations of at least 30 ms. Events
  sort by start time and can overlap. Pitch defaults to 205 Hz and intensity to 1.
- `intensityAt(ms, multiplier)` and `frequencyOffsetAt(ms, deltaHz)` are
  linear curves. Times are absolute integer milliseconds. Inserting a point
  at an existing time replaces that value. Curves hold their end values.
- Builders return false on invalid individual arguments. The service validates
  combined pitch (100–300 Hz) and total duration (5 seconds) on preparation.
  Limits are 64 events, 64 points per curve and 6000 bytes after encoding.
- `prepare()` synthesizes without playing. `play()` automatically prepares a
  cold pattern. A cached start still uploads PCM to the driver. Sixteen
  prepared patterns share an LRU cache. An evicted pattern is prepared again
  on the next play. Editing a pattern invalidates its previous preparation.
- Playback calls return whether the operation was accepted locally. Observe
  `prepared`, `started`, `finished`, `interrupted`, `stopped` and
  `failed(code, detail)` asynchronously. A new play takes over the single
  motor. `stop()` during preparation cancels autoplay and retains preparation.
  During playback it stops only that player's stream. `release()` also
  drops cached samples and retains the editable pattern. Destruction releases
  the player. The legacy global stop command remains available to permitted apps.
- `tests/tactile.cpp` runs without a window. Run it on a device with the service
  active or pass its executable as the second argument to the Constellation
  haptics integration test to use simulated motor I/O.

## AHAP and timed playback (SDK 1.1)

The Stardust import stays `import LunarTactile 1.0`. Use a player owned
by the application. Here `document` is the AHAP JSON string.

```qml
property FocusTactilePlayer cue: FocusTactilePlayer {
    onStarted: console.log("Driver dispatch", lastDispatchMs)
    onFailed: function(code, detail) { console.warn(code, detail) }
}
function scheduleCue(document) {
    if (!cue.pattern.loadAhap(document)) return false
    return cue.playAt(FocusTactile.nowMs() + 250)
}
```

- `loadAhapFile(path)` reads a regular file accessible to the app. Both
  loaders accept up to 256 KiB and leave the previous pattern intact on
  parse failure. The resulting score must fit the normal transport limits.
- The supported AHAP 1.0/1.1 subset covers HapticTransient, HapticContinuous,
  HapticIntensity, HapticSharpness and linear HapticIntensityControl and
  HapticSharpnessControl curves. Times round to milliseconds. Point times
  are relative to the curve start. Repeated points at one time replace
  the earlier value. A transient uses the 30 ms Dry+ strike. Frequency
  in Hz is 190 + 25 × (sharpness + sharpness control). Missing event
  intensity and sharpness default to 1 and 0.5. Configuration metadata
  is ignored. Audio events and unsupported parameter types are rejected.
- `FocusTactile.nowMs()` uses CLOCK_MONOTONIC. `playAt(t)` schedules the
  beginning of the score, including any leading silence. Use a target
  up to 60 seconds ahead. A past deadline starts immediately. Cold players
  prepare first. Prepare in advance for timing-sensitive use.
- Once Scheduled, the service tracks the deadline independently of the
  application's event loop. Each prepared player has one pending start.
  Rescheduling replaces it. Stop, release and client disconnect cancel it.
  At most 16 cache entries can be pinned across clients. The motor still
  plays one stream at a time. Scheduling a playing player returns false.
- The deadline is a best-effort service wakeup. `lastDispatchMs` records
  the command time after PCM upload. `started` arrives after the driver
  acknowledges the initial FIFO transfer. Neither measures physical onset.
  For live controls see SDK 1.2 below.

To test a host build with simulated motor I/O, run from the workspace root
and substitute your Meson build directories as needed.

```sh
unshare -Ur python3 components/constellation/tests/haptics.py \
    .work/build/constellation .work/build/stardust/tactile-test \
    .work/build/stardust/tactile-ahap-test
```

## Live modulation (SDK 1.2)

Check `FocusTactile.liveAvailable` for driver support. Keep the existing QML
import. Start a continuous event, then call `adjust` from an interaction
handler while the player is in Playing. This example takes a normalized
position in the range 0–1.

```qml
property FocusTactilePlayer drag: FocusTactilePlayer {
    onAdjustmentFailed: function(code, detail) { console.warn(code, detail) }
}
function beginDrag() {
    drag.pattern.clear()
    drag.pattern.continuous(0, 3000, 0.85, 205)
    drag.play()
}
function dragMoved(position) {
    return drag.adjust(position, Math.round(25 * (position - 1)), 40)
}
function endDrag() { drag.stop() }
```

`adjust(gain, frequencyOffsetHz, rampMs = 20)` applies a multiplier (0–1,
resolution 0.001) and an integer pitch offset (−200…200 Hz) to the
remaining score, including its curves and overlapping events. The resulting
frequency of each event must stay in 100–300 Hz. A new adjustment ramps
from the current controls to absolute targets over 0–1000 ms. Values do
not accumulate. `adjust(1, 0)` restores the score. Replay starts unmodified.

- A true return means submitted. Invalid local arguments, a non-playing
  state or four pending adjustments return false. Coalesce fast gestures.
- `adjusted(effectiveMs)` gives the first affected sample's timeline position
  in milliseconds. Samples in the hardware FIFO are immutable. Changes
  take effect after buffered samples play, typically tens of milliseconds
  on courbet. The timeline is still limited to five seconds.
- `adjustmentFailed(code, detail)` does not stop the original playback.
  It can indicate an invalid pitch, no remaining samples or an unsupported
  driver. Isolated 30 ms kicks fit in the initial FIFO transfer. For those,
  choose pitch and intensity when building the pattern.
- Run `tactile-live-test` on courbet or append its host binary after
  `tactile-ahap-test` in the integration command above.
