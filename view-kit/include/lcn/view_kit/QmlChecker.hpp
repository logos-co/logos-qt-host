#pragma once
// QmlChecker.hpp: unified build-time QML, JS, resource-folder, and view.cbor checker [G1212, Q5-C2].
// Absorbs logos-view-module-runtime's T1 scanner and logos-module-builder's ui_resource_check.py on
// top of logos-qt-host's canonical <lcn/qt/qml_imports.hpp>, ViewResources, and ViewFiles.
// Pure C++17, zero Qt dependency.

#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lcn::view_kit {

struct Finding {
    std::string path;
    int line = 1;
    int col = 1;
    std::string rule;
    std::string what;
};

struct QmlCheckOptions {
    bool tests = false;
    bool isViewDir = false;
    bool noResourceCheck = false;
    std::string exemptBackend;
    std::set<std::string> extraModules;
};

struct QmlCheckReport {
    std::vector<Finding> findings;
    std::size_t filesScanned = 0;
    std::string ioError;

    bool ok() const { return ioError.empty() && findings.empty(); }
};

// Returns true if `uri` is reserved (`QML`, `Qt`, `Qt*`, or any shared/reserved `Logos.<X>` in
// <lcn/qt/qml_imports.hpp>) and therefore cannot be claimed by a view's `qmldir` or `--module` [Q5-C2].
bool isReservedModuleUri(std::string_view uri);

// Scans a single in-memory QML/JS/MJS document.
void scanSource(const std::string& path, std::string_view src, bool isQml, const std::set<std::string>& appModules,
    bool tests, std::vector<Finding>& out);

// Runs the complete check over one or more files or directories.
QmlCheckReport checkPaths(const std::vector<std::string>& roots, const QmlCheckOptions& opts);

// Prints the canonical allowed/refused/Logos QML import lists from <lcn/qt/qml_imports.hpp>.
void printImportList(std::ostream& out);

}  // namespace lcn::view_kit
