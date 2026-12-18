#pragma once
// FormAHostServices.hpp: `Logos.View 1.0` `HostServices` implementation backed by Linux Form A
// `FormAViewHost` (`SCM_RIGHTS` fds, max 8 open read fds, `active`/`density` signals) [B2-C1].

#if defined(__linux__)

#include "ViewHost.hpp"

#include <memory>

class QQmlEngine;

namespace lcn::qt_host {
class FormAViewHost;
}

namespace lcn::qt_host::view {

std::unique_ptr<HostServices> createFormAHostServices(FormAViewHost* host, QQmlEngine* engine);

}  // namespace lcn::qt_host::view

#endif  // defined(__linux__)
