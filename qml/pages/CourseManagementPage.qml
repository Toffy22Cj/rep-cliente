import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Rep
import "../components"

Page {
    id: root
    title: "Gestión de Cursos"
    background: Rectangle { color: Theme.background }
    property var stackView: StackView.view

    Component.onCompleted: adminViewModel.loadCursos()

    Toast { id: toast }

    Connections {
        target: adminViewModel
        function onOperationSuccess(msg) {
            toast.mostrar(msg, "exito")
            adminViewModel.loadCursos()
            createDialog.close()
        }
        function onErrorOccurred(err) {
            toast.mostrar(err, "error")
        }
    }

    header: PageHeader { title: "Gestión de Cursos" }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 15

        Button {
            text: "+ Nuevo Curso"
            highlighted: true
            enabled: sincronizacion.enLinea
            onClicked: createDialog.openCreate()
        }

        EmptyState {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: courseList.count === 0
            title: qsTr("No hay cursos registrados")
            message: qsTr("Cree el primer grado y grupo con «+ Nuevo Curso».")
        }

        ListView {
            id: courseList
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: count > 0
            clip: true
            model: adminViewModel.cursoModel
            spacing: 8

            delegate: Rectangle {
                width: courseList.width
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
                        color: Theme.warning
                        Label { anchors.centerIn: parent; text: "🎓"; }
                    }

                    Label { 
                        text: "Grado " + model.grado + " - Grupo " + model.grupo
                        font.bold: true
                        font.pixelSize: 16
                        Layout.fillWidth: true
                    }

                    Button {
                        text: "✏️"
                        flat: true
                        enabled: sincronizacion.enLinea
                        Accessible.name: qsTr("Editar curso")
                        onClicked: createDialog.openEdit(model.id, model.grado, model.grupo)
                    }

                    Button {
                        text: "🗑️"
                        flat: true
                        enabled: sincronizacion.enLinea
                        Accessible.name: qsTr("Eliminar curso")
                        onClicked: deleteDialog.openWith(model.id, "Grado " + model.grado + " - Grupo " + model.grupo)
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
        title: editMode ? "Editar Curso" : "Nuevo Curso"
        standardButtons: Dialog.Save | Dialog.Cancel

        property bool editMode: false
        property int editId: 0

        function openCreate() {
            editMode = false
            editId = 0
            gradoField.text = ""
            grupoField.text = ""
            open()
        }

        function openEdit(id, grado, grupo) {
            editMode = true
            editId = id
            gradoField.text = grado
            grupoField.text = grupo
            open()
        }

        ColumnLayout {
            width: parent.width
            spacing: 15

            TextField {
                id: gradoField
                placeholderText: "Grado (Ej: 11)"
                validator: IntValidator { bottom: 1; top: 12 }
                Layout.fillWidth: true
            }
            TextField {
                id: grupoField
                placeholderText: "Grupo (Ej: A)"
                Layout.fillWidth: true
            }
        }

        onAccepted: {
            if (editMode) {
                adminViewModel.updateCurso(editId, parseInt(gradoField.text), grupoField.text)
            } else {
                adminViewModel.createCurso(parseInt(gradoField.text), grupoField.text)
            }
            gradoField.clear(); grupoField.clear()
        }
    }

    Dialog {
        id: deleteDialog
        anchors.centerIn: parent
        width: 380
        modal: true
        title: qsTr("Eliminar curso")
        standardButtons: Dialog.Yes | Dialog.No
        property int targetId: 0
        property string targetLabel: ""
        function openWith(id, label) { targetId = id; targetLabel = label; open() }
        Label {
            width: parent.width
            wrapMode: Text.WordWrap
            text: qsTr("¿Seguro que desea eliminar «%1»? Esta acción no puede deshacerse.").arg(deleteDialog.targetLabel)
        }
        onAccepted: adminViewModel.deleteCurso(targetId)
    }
}
