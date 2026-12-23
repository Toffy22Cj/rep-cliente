import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Rep
import "../components"

Page {
    id: root
    title: "Gestión de Materias"
    background: Rectangle { color: Theme.background }
    property var stackView: StackView.view

    Component.onCompleted: adminViewModel.loadMaterias()

    Toast { id: toast }

    Connections {
        target: adminViewModel
        function onOperationSuccess(msg) {
            toast.mostrar(msg, "exito")
            adminViewModel.loadMaterias()
            createDialog.close()
        }
        function onErrorOccurred(err) {
            toast.mostrar(err, "error")
        }
    }

    header: PageHeader { title: "Gestión de Materias" }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 15

        Button {
            text: "+ Nueva Materia"
            highlighted: true
            enabled: sincronizacion.enLinea
            onClicked: createDialog.openCreate()
        }

        EmptyState {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: subjectList.count === 0
            title: qsTr("No hay materias registradas")
            message: qsTr("Cree la primera asignatura con «+ Nueva Materia».")
        }

        ListView {
            id: subjectList
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: count > 0
            clip: true
            model: adminViewModel.materiaModel
            spacing: 8

            delegate: Rectangle {
                width: subjectList.width
                height: 60
                color: "white"
                radius: 8
                border.color: Theme.border

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 15
                    spacing: 20

                    Rectangle {
                        width: 30; height: 30; radius: 15
                        color: Theme.purple
                        Label { anchors.centerIn: parent; text: "📖"; }
                    }

                    Label { 
                        text: model.nombre
                        font.bold: true
                        font.pixelSize: 16
                        Layout.fillWidth: true
                    }

                    Button {
                        text: "✏️"
                        flat: true
                        enabled: sincronizacion.enLinea
                        Accessible.name: qsTr("Editar materia")
                        onClicked: createDialog.openEdit(model.id, model.nombre)
                    }

                    Button {
                        text: "🗑️"
                        flat: true
                        enabled: sincronizacion.enLinea
                        Accessible.name: qsTr("Eliminar materia")
                        onClicked: deleteDialog.openWith(model.id, model.nombre)
                    }
                }
            }
        }
    }

    Dialog {
        id: createDialog
        anchors.centerIn: parent
        width: 300
        modal: true
        title: editMode ? "Editar Materia" : "Nueva Materia"
        standardButtons: Dialog.Save | Dialog.Cancel

        property bool editMode: false
        property int editId: 0

        function openCreate() {
            editMode = false
            editId = 0
            nombreField.text = ""
            open()
        }

        function openEdit(id, nombre) {
            editMode = true
            editId = id
            nombreField.text = nombre
            open()
        }

        TextField {
            id: nombreField
            placeholderText: "Nombre de la Materia"
            width: parent.width
        }

        onAccepted: {
            if (editMode) {
                adminViewModel.updateMateria(editId, nombreField.text)
            } else {
                adminViewModel.createMateria(nombreField.text)
            }
            nombreField.clear()
        }
    }

    Dialog {
        id: deleteDialog
        anchors.centerIn: parent
        width: 380
        modal: true
        title: qsTr("Eliminar materia")
        standardButtons: Dialog.Yes | Dialog.No
        property int targetId: 0
        property string targetLabel: ""
        function openWith(id, label) { targetId = id; targetLabel = label; open() }
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            text: qsTr("¿Seguro que desea eliminar «%1»? Esta acción no puede deshacerse.").arg(deleteDialog.targetLabel)
        }
        onAccepted: adminViewModel.deleteMateria(targetId)
    }
}
