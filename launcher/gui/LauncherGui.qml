import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: root
    visible: true
    width: 820
    height: 620
    minimumWidth: 680
    minimumHeight: 500
    title: qsTr("REP Launcher · Centro de control")
    color: "#F5F7FA"

    property string toastText: ""
    property string toastLevel: "info"

    Connections {
        target: launcherGui
        function onNotification(message, level) {
            root.toastText = message
            root.toastLevel = level
            toastTimer.restart()
        }
    }

    Timer { id: toastTimer; interval: 4500; onTriggered: root.toastText = "" }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 14

        // Cabecera
        RowLayout {
            Layout.fillWidth: true
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Label {
                    text: qsTr("REP Launcher")
                    font.pixelSize: 22
                    font.weight: Font.Bold
                    color: "#0F172A"
                }
                Label {
                    text: qsTr("Centro de control del sistema · %1").arg(launcherGui.hardwareInfo)
                    font.pixelSize: 12
                    color: "#475569"
                }
            }
            Button {
                text: qsTr("Abrir cliente REP")
                highlighted: true
                onClicked: launcherGui.launchDesktopClient()
            }
        }

        // Tarjeta de estado del backend
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: statusCol.implicitHeight + 24
            radius: 10
            color: "#FFFFFF"
            border.color: "#E2E8F0"

            ColumnLayout {
                id: statusCol
                anchors.fill: parent
                anchors.margins: 12
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    Rectangle {
                        width: 12; height: 12; radius: 6
                        color: launcherGui.backendHealthy ? "#16A34A" : "#DC2626"
                    }
                    Label {
                        text: launcherGui.backendHealthy ? qsTr("Backend operativo") : qsTr("Backend detenido o sin respuesta")
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                        color: "#0F172A"
                        Layout.fillWidth: true
                    }
                    Label {
                        text: launcherGui.serverUrl
                        color: "#64748B"
                        font.pixelSize: 12
                    }
                }

                Label {
                    text: launcherGui.backendSummary + (launcherGui.backendPid > 0 ? " (PID " + launcherGui.backendPid + ")" : "")
                    color: "#334155"
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }

                RowLayout {
                    spacing: 8
                    Button { text: qsTr("Actualizar estado"); enabled: !launcherGui.busy; onClicked: launcherGui.refreshStatus() }
                    Button { text: qsTr("Iniciar servidor"); enabled: !launcherGui.busy && !launcherGui.backendHealthy; onClicked: launcherGui.startServerDetached() }
                    Button { text: qsTr("Detener servidor"); enabled: !launcherGui.busy && launcherGui.backendHealthy; onClicked: confirmStop.open() }
                    Button { text: qsTr("Crear respaldo SQLite"); enabled: !launcherGui.busy; onClicked: launcherGui.createBackup() }
                }
            }
        }

        // Tarjeta de actualizaciones y rutas
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: updCol.implicitHeight + 24
            radius: 10
            color: "#FFFFFF"
            border.color: "#E2E8F0"

            ColumnLayout {
                id: updCol
                anchors.fill: parent
                anchors.margins: 12
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        text: qsTr("Actualizaciones y diagnóstico")
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                        color: "#0F172A"
                        Layout.fillWidth: true
                    }
                    BusyIndicator { running: launcherGui.busy; visible: running; implicitWidth: 22; implicitHeight: 22 }
                }
                Label {
                    text: qsTr("Estado: %1").arg(launcherGui.updateSummary)
                    color: "#334155"
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }
                Label {
                    text: qsTr("Datos: %1 · Backups: %2").arg(launcherGui.dataDir).arg(launcherGui.backupDir)
                    color: "#64748B"
                    font.pixelSize: 12
                    elide: Text.ElideMiddle
                    Layout.fillWidth: true
                }
                RowLayout {
                    spacing: 8
                    Button { text: qsTr("Comprobar actualizaciones"); enabled: !launcherGui.busy; onClicked: launcherGui.checkUpdates() }
                    Button { text: qsTr("Ver historial de actualizaciones"); enabled: !launcherGui.busy; onClicked: launcherGui.loadUpdateHistory() }
                }
            }
        }

        // Banner de notificación
        Rectangle {
            visible: root.toastText !== ""
            Layout.fillWidth: true
            implicitHeight: toastLbl.implicitHeight + 16
            radius: 8
            color: root.toastLevel === "error" ? "#FEE2E2" : (root.toastLevel === "exito" ? "#DCFCE7" : "#DBEAFE")
            Label {
                id: toastLbl
                anchors.fill: parent
                anchors.margins: 8
                text: root.toastText
                color: "#0F172A"
                wrapMode: Text.WordWrap
            }
        }

        // Registro de actividad / diagnóstico
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 10
            color: "#FFFFFF"
            border.color: "#E2E8F0"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                spacing: 6
                Label {
                    text: qsTr("Registro de operaciones")
                    font.weight: Font.DemiBold
                    color: "#0F172A"
                }
                ListView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: launcherGui.activityLog
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Label {
                        required property string modelData
                        width: ListView.view.width
                        text: modelData
                        font.pixelSize: 12
                        color: "#334155"
                        wrapMode: Text.WordWrap
                        padding: 3
                    }
                }
            }
        }
    }

    Dialog {
        id: confirmStop
        anchors.centerIn: parent
        modal: true
        title: qsTr("Detener servidor REP")
        standardButtons: Dialog.Yes | Dialog.No
        Label {
            width: 360
            wrapMode: Text.WordWrap
            text: qsTr("¿Seguro que desea detener el servidor REP? Compruebe que no haya evaluaciones o entregas activas antes de detenerlo.")
        }
        onAccepted: launcherGui.stopServer()
    }
}
