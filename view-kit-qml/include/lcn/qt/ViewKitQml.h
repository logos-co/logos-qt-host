#pragma once
// ViewKitQml.h: registers the host's vetted `qrc:/qt/qml/Logos/ViewKit/` QML resources [G1214, Q5-C5].
// Links Qt6::Core/Qml/Quick/QuickControls2 ONLY — zero Qt Widgets.

namespace lcn::qt::view_kit {

// Initializes the static Qt resource archive `lcn_view_kit_qml` so `import Logos.ViewKit` resolves
// from `qrc:/qt/qml/Logos/ViewKit/` in both `lcn-qt-view-host` (Form A) and `lcn-qt-host` (Form B).
// Safe to call multiple times.
void initResources();

}  // namespace lcn::qt::view_kit
