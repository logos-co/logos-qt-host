import QtQuick
import QtQuick.Controls

TextField {
    id: control
    ContextMenu.menu: ViewTextContextMenu {
        editor: control
    }
}
