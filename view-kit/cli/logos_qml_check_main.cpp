#include <lcn/view_kit/QmlChecker.hpp>

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void usage(std::ostream& os)
{
    os << "Usage: logos-qml-check [--tests] [--module <uri>]... [--view-dir <dir>]\n"
          "                       [--exempt-backend <rel>] [--no-resource-check] <file or folder>...\n"
          "       logos-qml-check --list\n";
}

}  // namespace

int main(int argc, char** argv)
{
    lcn::view_kit::QmlCheckOptions opts;
    std::vector<std::string> roots;

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--tests") {
            opts.tests = true;
        } else if (a == "--no-resource-check") {
            opts.noResourceCheck = true;
        } else if (a == "--module" && i + 1 < argc) {
            opts.extraModules.insert(argv[++i]);
        } else if (a == "--view-dir" && i + 1 < argc) {
            opts.isViewDir = true;
            roots.emplace_back(argv[++i]);
        } else if (a == "--exempt-backend" && i + 1 < argc) {
            opts.exemptBackend = argv[++i];
        } else if (a == "--list") {
            lcn::view_kit::printImportList(std::cout);
            return 0;
        } else if (a == "-h" || a == "--help") {
            usage(std::cout);
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "logos-qml-check: unknown option " << a << "\n";
            return 2;
        } else {
            roots.emplace_back(a);
        }
    }

    if (roots.empty()) {
        usage(std::cerr);
        return 2;
    }

    const lcn::view_kit::QmlCheckReport rep = lcn::view_kit::checkPaths(roots, opts);
    if (!rep.ioError.empty()) {
        std::cerr << "logos-qml-check: " << rep.ioError << "\n";
        return 2;
    }
    for (const auto& f : rep.findings) {
        std::cout << f.path << ":" << f.line << ":" << f.col << ": [" << f.rule << "] " << f.what << "\n";
    }
    if (!rep.findings.empty()) {
        std::cerr << "logos-qml-check: " << rep.findings.size() << " finding" << (rep.findings.size() == 1 ? "" : "s")
                  << " in " << rep.filesScanned << " file" << (rep.filesScanned == 1 ? "" : "s") << "\n";
        return 1;
    }
    return 0;
}
