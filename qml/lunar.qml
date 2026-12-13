// SPDX-License-Identifier: MIT
import Stardust 1.0

Window {
    title: "Lunar"
    background: "#090b12"
    padding: 16
    spacing: 16

    Label { text: "Настройки"; fontSize: 32; bold: true }
    Container {
        material: "lunar"
        preferredHeight: 94
        radius: 19
        padding: 19
        spacing: 4
        scale: pressed ? 0.97 : 1
        Label { text: "Lunar"; fontSize: 21; bold: true }
        Label { text: "Об устройстве  ›"; textColor: "#d5daf0"; fontSize: 14 }
    }
}
