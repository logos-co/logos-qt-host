import QtQuick
import QtQuick.Controls

DoubleSpinBox {
    id: control

    readonly property ViewTextContextMenu _lcnTextMenu: ViewTextContextMenu {
        editor: control.contentItem
    }

    function attachTextContextMenu() {
        if (control.contentItem) {
            control.contentItem.ContextMenu.menu = control._lcnTextMenu
        }
    }

    Component.onCompleted: attachTextContextMenu()
    onContentItemChanged: attachTextContextMenu()
}
