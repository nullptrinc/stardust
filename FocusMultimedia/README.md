# System ringtones

Settings discovers regular WAV files in
`/private/system/FocusMultimedia/Sound/Ringtones` when the app opens.
Use 1–63 ASCII letters, digits, underscores or hyphens for the base name.
Use 48 kHz stereo PCM16 and a lowercase .wav extension. Maximum duration is 60 s.

The matching file in
`/private/system/FocusTactile/CoreSync/Multimedia/Ringtones` has the same
base name and the .ltac extension. Compile with the full WAV duration including
any final rest. The stock pairs use Mix. The -notes and -phrase files remain
available through ltac without adding duplicate choices to Settings.

Stardust exposes a single-play QML player. The caller needs
`system.audio.playback` and `system.haptics.control`. On the Sound page
Settings also uses `system.audio.control` to persist the selection.

```qml
import FocusMultimedia 1.0
import Constellation 1.0

// Inside a Window
property Blink output: Blink { path: "/blinks/audio/output" }
property FocusRingtone tone: FocusRingtone {}
function preview() {
    tone.play(output.values.ringtone, !!output.values.syncVibration)
}
function cancelPreview() { tone.stop() }
```

The audio mixer applies silent mode and volume to the ringtone stream.
When sync is enabled, the player prepares the matching score and schedules
both streams on a shared monotonic clock. Hardware output latency is
uncompensated. A missing score leaves audio playback available.
