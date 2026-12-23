import QtQuick
import QtQuick.Controls
import Rep

// Botón de actualizar con icono dibujado en Canvas (evita glifos faltantes como ↻ en Android).
ToolButton {
    id: control
    implicitWidth: 40
    implicitHeight: 40
    Accessible.name: qsTr("Actualizar")

    background: Rectangle {
        radius: Theme.radiusM
        color: control.down ? Theme.border : control.hovered ? Theme.surfaceAlt : "transparent"
    }

    contentItem: Item {
        Canvas {
            id: icono
            width: 20
            height: 20
            anchors.centerIn: parent
            opacity: control.enabled ? 1.0 : 0.45
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.strokeStyle = String(Theme.textPrimary)
                ctx.fillStyle = String(Theme.textPrimary)
                ctx.lineWidth = 2.0
                ctx.lineCap = "round"
                const cx = width / 2
                const cy = height / 2
                const r = 6.5
                ctx.beginPath()
                ctx.arc(cx, cy, r, -Math.PI * 0.25, Math.PI * 1.45, false)
                ctx.stroke()
                // Punta de flecha arriba a la derecha
                const ax = cx + r * Math.cos(-Math.PI * 0.25)
                const ay = cy + r * Math.sin(-Math.PI * 0.25)
                ctx.beginPath()
                ctx.moveTo(ax + 1.5, ay - 4.5)
                ctx.lineTo(ax + 2.5, ay + 1.5)
                ctx.lineTo(ax - 3.5, ay + 0.5)
                ctx.closePath()
                ctx.fill()
            }
            Component.onCompleted: requestPaint()
        }
    }
}
