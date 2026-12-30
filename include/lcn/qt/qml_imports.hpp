// lcn/qt/qml_imports.hpp — canonical list of QML modules a view may load [G1210, retiring G1160]:
// the ONE source of truth read by both LcnQt::guard (AllowedQtModules.h, SharedLogosModules.h) and
// the build-time QML checker (logos-qml-check). Pure C++17, zero Qt dependency.
//
// An entry is one exact module: its folder under each of Qt's import roots, and nothing under it.
// `QtQml` does not let `QtQml/XmlListModel` in.
//
// `use` says who imports it:
// - `View`: a view may import it;
// - `Dependency`: a listed module loads it itself (a qmldir `import … auto` or `depends`), so the
//   sandbox must let its folder load, but a view's own source does not name it (logos-qml-check
//   refuses that).
#ifndef LCN_QT_QML_IMPORTS_HPP
#define LCN_QT_QML_IMPORTS_HPP

#include <string>
#include <string_view>

namespace lcn::qt::qml_imports {

enum class Use { View, Dependency };

struct Allowed {
    std::string_view uri;
    Use use;
    std::string_view why;
};

// Of Qt's QML modules, these and no other.
inline constexpr Allowed kAllowedQtModules[] = {
    {"QtQml", Use::View, "QML's base types"},
    {"QtQml.Models", Use::View, "ListModel, DelegateModel, ObjectModel"},
    {"QML", Use::Dependency, "QtQml's builtins (QtQml's qmldir imports it)"},
    {"QtQml.WorkerScript", Use::Dependency, "QtQml's qmldir imports it auto; WorkerScript.source is a URL"},
    {"QtQuick", Use::View, "the item types"},
    {"QtQuick.Window", Use::View, "Window, Screen"},
    {"QtQuick.Layouts", Use::View, "RowLayout, ColumnLayout, GridLayout"},
    {"QtQuick.Controls", Use::View, "the controls"},
    {"QtQuick.Controls.impl", Use::Dependency, "QtQuick.Controls loads it; the design system's LogosIcon imports it"},
    {"QtQuick.Controls.Basic", Use::Dependency, "the Basic style, the one the Qt host sets"},
    {"QtQuick.Controls.Basic.impl", Use::Dependency, "the Basic style loads it"},
    {"QtQuick.Templates", Use::View, "QtQuick.Controls loads it; the design system imports it as T"},
    {"QtQuick.Effects", Use::View, "MultiEffect; the design system imports it"},
    {"QtQuick.Shapes", Use::View, "Shape, ShapePath; the design system imports it"},
    {"Qt.labs.qmlmodels", Use::View, "TableModel, DelegateChooser; QtQuick.Controls' TableViewDelegate imports it"},
};

struct Refused {
    std::string_view uri;
    std::string_view why;
};

// Qt's modules that hand a view a file path, or write a file where the view says. Refused even inside
// an allowed module's tree; the embedder refuses them on its own engines too, and loads no view while
// its process could import one. What replaces them is Host.pickFile and Host.saveFile.
inline constexpr Refused kRefusedQtModules[] = {
    {"QtCore", "its Settings writes a file where a view says, and StandardPaths names the person's folders"},
    {"Qt.labs.folderlistmodel", "its FolderListModel lists any folder the process can read"},
    {"QtQuick.Dialogs", "its FileDialog and FolderDialog hand a view a path"},
    {"QtQuick.LocalStorage", "it writes a database outside the view's folder"},
    {"Qt.labs.settings", "its Settings writes a file where a view says"},
    {"Qt.labs.platform", "its FileDialog and FolderDialog hand a view a path"},
};

// Shared Logos.* design-system modules, resolved from the host's vetted resources (qrc:/qt/qml/Logos/<X>).
inline constexpr std::string_view kSharedLogosModules[] = {"Theme", "Controls", "Icons", "Layouts"};

// Reserved Logos.* modules provided by the host/runtime in C++ or vetted qrc resources:
// - `Logos.View`: view surface bridge
// - `Logos.ViewKit`: in-view Popup.Item text-control context menu and wrappers [G1210, G1214]
// - `Logos.Testing`: test harness only (admitted under `--tests`)
// RestrictedUrlInterceptor keeps a view's untrusted tree from shadowing any of these.
inline constexpr std::string_view kReservedLogosModules[] = {"View", "ViewKit", "Testing"};

// `QtQuick.Controls` -> `QtQuick/Controls`: the module's folder under an import root.
inline std::string folderOf(std::string_view uri)
{
    std::string out(uri);
    for (char& c : out)
        if (c == '.') c = '/';
    return out;
}

inline const Allowed* findAllowed(std::string_view uri)
{
    for (const auto& a : kAllowedQtModules)
        if (a.uri == uri) return &a;
    return nullptr;
}

inline const Refused* findRefused(std::string_view uri)
{
    for (const auto& r : kRefusedQtModules)
        if (r.uri == uri) return &r;
    return nullptr;
}

} // namespace lcn::qt::qml_imports

#endif // LCN_QT_QML_IMPORTS_HPP
