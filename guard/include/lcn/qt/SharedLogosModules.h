#pragma once

#include <lcn/qt/qml_imports.hpp>

#include <QString>
#include <QStringList>

namespace lcn::qt::sandbox {

// The shared Logos.* QML modules, from the canonical list (<lcn/qt/qml_imports.hpp>, G1210). The
// design system's are the program's own resources (linked in: qrc:/qt/qml/Logos/<X>), never a folder.
// RestrictedUrlInterceptor keeps `import Logos.<X>` from resolving in a plugin tree, even when it holds
// a colliding path (an asset-only qml/icons/, say): the design system's modules, and Logos.View,
// Logos.ViewKit, and Logos.Testing, which the host/runtime provides and no untrusted folder answers for.

// The design system's modules.
inline const QStringList& kSharedLogosModules()
{
    static const QStringList v = [] {
        QStringList out;
        for (auto m : lcn::qt::qml_imports::kSharedLogosModules)
            out << QString::fromUtf8(m.data(), static_cast<qsizetype>(m.size()));
        return out;
    }();
    return v;
}

// Every Logos.<X> a plugin tree may not answer for.
inline const QStringList& kReservedLogosModules()
{
    static const QStringList v = [] {
        QStringList out = kSharedLogosModules();
        for (auto m : lcn::qt::qml_imports::kReservedLogosModules)
            out << QString::fromUtf8(m.data(), static_cast<qsizetype>(m.size()));
        return out;
    }();
    return v;
}

} // namespace lcn::qt::sandbox
