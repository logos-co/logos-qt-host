#pragma once
// FormBHostServices.hpp: `Logos.View 1.0` `HostServices` implementation backed by Form B
// `FormBViewBridge` (`active`/`density` updates and §8 file pick/save) [B2-C1, G1223].

#include "ViewHost.hpp"

#include <memory>

class QQmlEngine;

namespace lcn::qt_host {
class FormBViewBridge;
}

namespace lcn::qt_host::view {

std::unique_ptr<HostServices> createFormBHostServices(FormBViewBridge* bridge, QQmlEngine* engine);

}  // namespace lcn::qt_host::view
