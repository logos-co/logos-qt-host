// ViewTextContextMenu.qml — in-view Popup.Item editing context menu [G1214, Q5-C4].
// Replaces Qt 6.12.1's Basic/impl/TextEditingContextMenu (which opens as Popup.Window outside
// Wayland and is refused by LcnQt::guard [G1167]). Uses only QtQuick + QtQuick.Controls and plain
// MenuItems (zero T.Action shortcuts registered in QShortcutMap).
import QtQuick
import QtQuick.Controls

Menu {
    id: menu
    popupType: Popup.Item

    property Item editor: null

    readonly property bool isReadOnly: !editor || Boolean(editor.readOnly)
    readonly property bool isPassword: Boolean(editor)
        && editor.echoMode !== undefined
        && editor.echoMode !== TextInput.Normal
    readonly property bool hasSelection: Boolean(editor)
        && typeof editor.selectedText === "string"
        && editor.selectedText.length > 0
    readonly property bool hasText: Boolean(editor)
        && typeof editor.text === "string"
        && editor.text.length > 0

    MenuItem {
        objectName: "lcnViewMenuUndo"
        text: qsTr("Undo")
        enabled: !menu.isReadOnly && Boolean(menu.editor) && Boolean(menu.editor.canUndo)
            && typeof menu.editor.undo === "function"
        onTriggered: {
            if (menu.editor) menu.editor.undo()
        }
    }

    MenuItem {
        objectName: "lcnViewMenuRedo"
        text: qsTr("Redo")
        enabled: !menu.isReadOnly && Boolean(menu.editor) && Boolean(menu.editor.canRedo)
            && typeof menu.editor.redo === "function"
        onTriggered: {
            if (menu.editor) menu.editor.redo()
        }
    }

    MenuSeparator {}

    MenuItem {
        objectName: "lcnViewMenuCut"
        text: qsTr("Cut")
        enabled: !menu.isReadOnly && !menu.isPassword && menu.hasSelection
            && Boolean(menu.editor) && typeof menu.editor.cut === "function"
        onTriggered: {
            if (menu.editor) menu.editor.cut()
        }
    }

    MenuItem {
        objectName: "lcnViewMenuCopy"
        text: qsTr("Copy")
        enabled: !menu.isPassword && menu.hasSelection
            && Boolean(menu.editor) && typeof menu.editor.copy === "function"
        onTriggered: {
            if (menu.editor) menu.editor.copy()
        }
    }

    MenuItem {
        objectName: "lcnViewMenuPaste"
        text: qsTr("Paste")
        enabled: !menu.isReadOnly && Boolean(menu.editor) && typeof menu.editor.paste === "function"
            && (menu.editor.canPaste === undefined || Boolean(menu.editor.canPaste))
        onTriggered: {
            if (menu.editor) menu.editor.paste()
        }
    }

    MenuItem {
        objectName: "lcnViewMenuDelete"
        text: qsTr("Delete")
        enabled: !menu.isReadOnly && menu.hasSelection
            && Boolean(menu.editor) && typeof menu.editor.remove === "function"
        onTriggered: {
            if (menu.editor) menu.editor.remove(menu.editor.selectionStart, menu.editor.selectionEnd)
        }
    }

    MenuSeparator {}

    MenuItem {
        objectName: "lcnViewMenuSelectAll"
        text: qsTr("Select All")
        enabled: menu.hasText && Boolean(menu.editor) && typeof menu.editor.selectAll === "function"
        onTriggered: {
            if (menu.editor) menu.editor.selectAll()
        }
    }
}
