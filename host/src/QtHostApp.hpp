#pragma once
// QtHostApp.hpp: single-image Qt host program runner (`lcn-qt-view-host` when
// LCN_QT_HOST_WITH_WIDGETS == 0, `lcn-qt-host` when LCN_QT_HOST_WITH_WIDGETS == 1)
// [G1180, G1184, Q2-C1, Q2-C3, Q2-C4, Q2-C5].

namespace lcn::qt_host {

int runHostMain(int argc, char** argv);

}  // namespace lcn::qt_host
