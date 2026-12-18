import QtQuick
import QtQuick.Controls

TextArea {
    id: control
    ContextMenu.menu: ViewTextContextMenu {
        editor: control
    }
}
