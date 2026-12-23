import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Rep
import "pages"
import "components"

/*
 * Ventana independiente de Administración dentro del mismo proceso appRep.
 * Comparte SessionManager, ApiCliente, AdminViewModel, Descubrimiento y Sincronizacion,
 * pero mantiene su propia navegación lateral y StackView aislados de MainWindow.
 */
ApplicationWindow {
    id: adminWin
    visible: true
    width: 1320
    height: 840
    minimumWidth: 960
    minimumHeight: 640
    title: qsTr("REP · Administración")
    color: Theme.background
    font.family: Theme.fontFamily
    font.pixelSize: Theme.fontBody

    signal closedByUser()

    property string activeRoute: "pages/AdminDashboard.qml"

    readonly property var navItems: [
        { label: qsTr("Inicio"), icon: "🏠", page: "pages/AdminDashboard.qml" },
        { label: qsTr("Usuarios"), icon: "👥", page: "pages/UserManagementPage.qml" },
        { label: qsTr("Cursos"), icon: "🏫", page: "pages/CourseManagementPage.qml" },
        { label: qsTr("Materias"), icon: "📖", page: "pages/SubjectManagementPage.qml" },
        { label: qsTr("Asignaciones"), icon: "🔗", page: "pages/AssignmentsManagementPage.qml" },
        { label: qsTr("Horario"), icon: "🕘", page: "pages/HorarioPage.qml" },
        { label: qsTr("Periodos"), icon: "📅", page: "pages/PeriodosPage.qml" },
        { label: qsTr("Mi perfil"), icon: "👤", page: "pages/PerfilPage.qml" }
    ]

    function navigateTo(pageUrl) {
        activeRoute = pageUrl
        stackView.replace(null, Qt.resolvedUrl(pageUrl))
    }

    onClosing: closedByUser()

    BannerConexion {
        id: bannerConexion
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        z: 10
    }

    Toast { id: adminToast }

    RowLayout {
        anchors.top: bannerConexion.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        spacing: 0

        // Barra lateral exclusiva de administración
        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: 230
            color: Theme.sidebar

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: Theme.spacingM
                spacing: Theme.spacingXs

                Label {
                    text: qsTr("REP Admin")
                    color: Theme.textOnDark
                    font.pixelSize: Theme.fontTitle
                    font.weight: Font.Bold
                    Layout.bottomMargin: Theme.spacingS
                }

                Repeater {
                    model: adminWin.navItems
                    delegate: ItemDelegate {
                        id: navBtn
                        required property var modelData
                        readonly property bool selected: adminWin.activeRoute === modelData.page
                        Layout.fillWidth: true
                        implicitHeight: 42
                        background: Rectangle {
                            radius: Theme.radiusM
                            color: navBtn.selected ? Theme.primary : (navBtn.hovered ? Qt.rgba(1, 1, 1, 0.08) : "transparent")
                        }
                        contentItem: RowLayout {
                            spacing: Theme.spacingS
                            Label { text: navBtn.modelData.icon; font.pixelSize: 16 }
                            Label {
                                text: navBtn.modelData.label
                                color: Theme.textOnDark
                                font.weight: navBtn.selected ? Font.DemiBold : Font.Normal
                                Layout.fillWidth: true
                            }
                        }
                        onClicked: adminWin.navigateTo(navBtn.modelData.page)
                    }
                }

                Item { Layout.fillHeight: true }

                Label {
                    text: sessionManager.userFullName
                    color: Theme.textOnDark
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                AppButton {
                    Layout.fillWidth: true
                    text: qsTr("Cerrar sesión")
                    variant: "secondary"
                    onClicked: sessionManager.clear()
                }
            }
        }

        // Área de contenido con StackView independiente (id "stackView" para compatibilidad con UserChip/PageHeader)
        StackView {
            id: stackView
            Layout.fillWidth: true
            Layout.fillHeight: true
            initialItem: Qt.resolvedUrl("pages/AdminDashboard.qml")
        }
    }
}
