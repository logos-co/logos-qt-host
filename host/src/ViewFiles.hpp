#pragma once
// ViewFiles.hpp: safe symlink-refusing (`openat(..., O_NOFOLLOW)`) validation of a view's
// `resource_folder`, `view.cbor`, `entry` QML file, and optional PNG `icon` [G1175, G1183, Q2-C2].
//
// Pure C++17 + POSIX, zero Qt dependency.

#include "CborMin.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace lcn::qt_host {

inline constexpr std::size_t kMaxViewIconBytes = 256u * 1024u;
inline constexpr std::uint32_t kMaxViewIconDim = 1024u;

struct ValidatedViewFiles {
    std::string canonicalResourceFolder;
    std::string entryAbsPath;
    std::optional<std::string> iconAbsPath;
    std::uint32_t iconWidth = 0;
    std::uint32_t iconHeight = 0;
    ViewMetadata metadata;
};

// Opens `resourceFolder` with O_DIRECTORY|O_NOFOLLOW (must be canonical and non-root), reads and
// parses `view.cbor` (1..4096 bytes, S_ISREG, no symlinks), verifies `entry` exists as a regular
// file via component-by-component `openat(..., O_NOFOLLOW)`, and if `icon` is present verifies
// S_ISREG, 1..256 KiB, 8-byte PNG signature, and IHDR width/height in 1..1024.
ParseResult<ValidatedViewFiles> validateViewResourceFolder(const std::string& resourceFolder);

}  // namespace lcn::qt_host
