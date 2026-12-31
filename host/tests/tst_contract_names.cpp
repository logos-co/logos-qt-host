// tst_contract_names.cpp: a contract's names in QML are the same in every language [G1484]. Linux only: there the shell's host has the
// person's LC_CTYPE, and the C library's `toupper` leaves `i` as it is in Turkish and in eight more names of glibc's. ctest makes the
// language's data itself (CMakeLists.txt), and LOCPATH names it.

#include "view/ContractDesc.hpp"

#include <cctype>
#include <clocale>
#include <cstdio>
#include <string>

namespace {

int failures = 0;

void same(const std::string& got, const char* want, const char* language)
{
    if (got == want) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s: \"%s\", expected \"%s\"\n", language, got.c_str(), want);
}

}  // namespace

int main()
{
    using lcn::qt_host::view::toCamelCase;
    using lcn::qt_host::view::toPascalCase;

    for (const char* language : {"C", "tr_TR.UTF-8"}) {
        if (!std::setlocale(LC_CTYPE, language)) {
            std::fprintf(stderr, "FAIL %s is not there; LOCPATH has to name it\n", language);
            return 1;
        }
        same(toCamelCase("list_installed"), "listInstalled", language);
        same(toCamelCase("_x_1a_id"), "x1aId", language);
        same(toCamelCase("IS_OK"), "ISOK", language);
        same(toPascalCase("is_ready"), "IsReady", language);
    }
    // The language is one in which the letters do go another way. Otherwise the rows above say nothing.
    volatile int i = 'i';
    if (std::toupper(i) == 'I') {
        ++failures;
        std::fprintf(stderr, "FAIL tr_TR.UTF-8 has no letters of its own here\n");
    }
    if (failures == 0) std::printf("tst_contract_names: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
