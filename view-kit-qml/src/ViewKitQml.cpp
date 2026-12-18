#include <lcn/qt/ViewKitQml.h>

#include <QtGlobal>

static void initViewKitQmlResourceArchive() { Q_INIT_RESOURCE(lcn_view_kit_qml); }

namespace lcn::qt::view_kit {

void initResources() { initViewKitQmlResourceArchive(); }

}  // namespace lcn::qt::view_kit
