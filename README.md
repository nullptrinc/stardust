# Stardust

See [LunarTactile](LunarTactile/README.md) for the C++ and QML haptics API.

Stardust is the application framework of [Starry](https://github.com/nullptrinc/starrysky),
in the spirit of BlackBerry 10's Cascades. An application describes its UI in
QML; the QtQml engine is used only as the language. Every property change,
bindings included, becomes a mutation for a render core that runs on its own
thread and owns the window, layout (StackLayout, DockLayout), implicit
animations, touch handling and GLES2 drawing. A busy application thread
therefore never stalls an animation: an `onClicked` handler that blocks for a
second leaves a running slide at 60 frames per second.

```qml
import Stardust 1.0

Window {
    layout: "dock"
    background: "#101425"
    Container {
        id: card
        padding: 18
        radius: 16
        background: card.pressed ? "#5a9cff" : "#2f80ed"
        scale: card.pressed ? 0.96 : 1
        onClicked: console.log("tapped")
        Label { text: "Tap me"; fontSize: 18; bold: true }
    }
}
```

Run it with `stardust app.qml`. Elements: `Window`, `Container`, `Label`,
`Timer`, `Plot`, `Image`, `Slider`. `STARDUST_TRACE=1` prints frame statistics for every
animation; `STARDUST_CAPTURE=file.ppm` saves one frame of the window.

## On-screen keyboard

Set `Window.inputMode` to `"text"`, `"password"` or `"pin"` while editing.
An empty string hides the keyboard. Starry delivers committed text through
Wayland text-input-v3 and sends Backspace and Enter through wl_keyboard.
Hold Space for 350 ms and slide horizontally to send Left/Right via
wl_keyboard. Handle `cursorMoved(delta)` to move one position per step.
The app owns the value and decides how to validate, display and submit it.
Stardust sends no surrounding text. The panel overlays the bottom 312
logical units (259 for PIN), so keep the active field above it.

```qml
import Stardust 1.0

Window {
    id: app
    property string value: ""
    inputMode: "text"
    property int cursor: 0
    onCursorMoved: function(delta) { cursor = Math.max(0, Math.min(value.length, cursor + delta)) }
    onTextCommitted: function(text) {
        value = value.slice(0, cursor) + text + value.slice(cursor)
        cursor += text.length
    }
    onBackspace: if (cursor > 0) {
        cursor -= 1
        value = value.slice(0, cursor) + value.slice(cursor + 1)
    }
    onAccepted: inputMode = ""
    Label {
        text: app.inputMode ? app.value.slice(0, app.cursor) + "|" + app.value.slice(app.cursor) : app.value || "Tap to type"
        onClicked: app.inputMode = "text"
    }
}
```

## Materials

Containers support rounded corners and the following material properties:

| Property | |
|---|---|
| `background`, `backgroundEnd` | a vertical gradient |
| `gloss` | glass: a brighter upper half with a horizon |
| `material` | `plain`, `brushed` metal, or `chrome` that reflects `Window.lightAngle` |
| `borderWidth`, `borderColor` | |
| `bevel` | lit top edge, shaded bottom; negative sinks it |
| `innerShadow`, `shadow`, `shadowColor` | a recess, a drop shadow |
| `innerGlow`, `glow`, `glowColor` | light inside and around the edge |

Labels add `textShadow`, `textShadowOffset`, `textGlow` (a real Gaussian
blur) and `textGlowColor`.

For a procedural moon and orbit use `Container { material: "lunar"; preferredHeight: 94; radius: 19 }`.
This dedicated GLES2 shader replaces the regular background and surface effects.
The artwork scales with height and stays anchored on the right. Place labels
on the left as in [lunar.qml](qml/lunar.qml).

## Slider

Bind `position` to a fraction from 0 to 1. `onMoved` previews a touch and
`onCommitted` receives the final fraction on release. Cancellation clears
`pressed` without committing. Use `textColor` for the filled track.

```qml
Slider {
    property real preview: 0
    position: pressed ? preview : 0.5
    onMoved: function(fraction) { preview = fraction }
    onCommitted: function(fraction) { console.log(fraction) }
}
```

## Images

```qml
Image {
    source: "icons/phone.png"
    fillMode: "fit"
    preferredWidth: 48
    preferredHeight: 48
    horizontalAlignment: "start"
    radius: 10
}
```

Local PNG paths resolve relative to the QML file. The default `fit` centers
the complete image. Use `crop` for a centered edge-to-edge crop or `stretch`
to fill both axes independently. Layout uses the original pixel dimensions
before alignment and preferred sizes. The QML thread decodes synchronously
(up to 4096 per side, 4194304 pixels total). Live instances share pixels and
a GL texture. Missing or invalid sources clear the image.

## System state

- `Theme` (in `Stardust 1.0`): the system accent and its shades (`accent`,
  `accentLit`, `accentGlow`, `accentShade`, `accentDeep`), shared by all apps
  through `/blinks/appearance`; `Theme.setAccent("#4fc3ff")` sends a control call.
- `import Constellation 1.0`: `Battery` for the battery, `Blink { path: ... }`
  for any object of the [Constellation](https://github.com/nullptrinc/constellation)
  namespace (`values`, `exists`, `publish({...})`).

Apps are packaged as `.apf` with [cosmic](https://github.com/nullptrinc/cosmic);
the system apps live in [sysapps](https://github.com/nullptrinc/sysapps).

## Building

Needs Qt 6 (Core, Qml), wayland, EGL, GLES2, freetype, libpng and the Constellation
client library.

```sh
meson setup build --prefix=/opt/starry --libdir=lib
ninja -C build
```

Run `python3 tests/artwork.py "$PWD/build/stardust"` in a Wayland session
with the default 360×640 client size and Liberation Sans installed under
`/usr/share/fonts/ttf`. The missing-image warning is expected.

## License

MIT, see [LICENSE](LICENSE).
