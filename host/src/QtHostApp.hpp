#pragma once
// QtHostApp.hpp: single-image Qt host program runner (`lcn-qt-view-host` when
// LCN_QT_HOST_WITH_WIDGETS == 0, `lcn-qt-host` when LCN_QT_HOST_WITH_WIDGETS == 1)
// [G1180, G1184, Q2-C1, Q2-C3, Q2-C4, Q2-C5].

#include <atomic>

namespace lcn::qt_host {

int runHostMain(int argc, char** argv);

// Pumps the Qt GUI thread's event loop until `done` becomes true so cross-thread `run_on_main`
// calls from `lcn_member_run` never deadlock if `app.exec()` exited early [Q2-R2].
void drainGuiEventsUntilDone(const std::atomic<bool>& done);

}  // namespace lcn::qt_host
