#pragma once
// QtViewConfigRoots.hpp: exact 32-byte schema commitment roots and pinned commitment identifiers for
// `schema/qt_view_config.cddl` (`qt_view.config`) and `logos.runtime_control` (INTERFACE §5.2,
// RC vtable v6 `schema_root`), recomputed by `tests/names/config_roots_ref.nim` against
// `logos-sdk-common` and verified on every build by the `qt-host-config-roots` flake check
// [SPEC CONFIG §6 l.203-206, SPEC INTERFACE §5.2, G1182, Q2-R1, Q5-C1]. Do not hand-edit.

#include <array>
#include <cstdint>

namespace lcn::qt_host {

inline constexpr const char* kQtViewConfigRootRule = "qt_view.config";
inline constexpr const char* kQtViewConfigCommitmentModel = "logos.commitment-model.2026-10";
inline constexpr const char* kQtViewConfigHashProfile = "logos.hash-profile.2026-08.choice-index";
inline constexpr const char* kQtViewConfigHashSuite = "logos.hash-suite.blake3-256";

inline constexpr const char* kQtViewConfigSchemaRootHex
    = "b9da62e98a04c9759244ad368a8c87ce163db885b5b7a5f68783c7cc9f7944bf";

inline constexpr const char* kQtViewConfigSubtreeRootHex
    = "88699ec9bb4a4f41cfcf58ab168900fc79ff58905a90a26bde77f74e7668a3d0";

inline constexpr std::array<std::uint8_t, 32> kQtViewConfigSchemaRoot = {
    0xb9u,
    0xdau,
    0x62u,
    0xe9u,
    0x8au,
    0x04u,
    0xc9u,
    0x75u,
    0x92u,
    0x44u,
    0xadu,
    0x36u,
    0x8au,
    0x8cu,
    0x87u,
    0xceu,
    0x16u,
    0x3du,
    0xb8u,
    0x85u,
    0xb5u,
    0xb7u,
    0xa5u,
    0xf6u,
    0x87u,
    0x83u,
    0xc7u,
    0xccu,
    0x9fu,
    0x79u,
    0x44u,
    0xbfu,
};

inline constexpr std::array<std::uint8_t, 32> kQtViewConfigSubtreeRoot = {
    0x88u,
    0x69u,
    0x9eu,
    0xc9u,
    0xbbu,
    0x4au,
    0x4fu,
    0x41u,
    0xcfu,
    0xcfu,
    0x58u,
    0xabu,
    0x16u,
    0x89u,
    0x00u,
    0xfcu,
    0x79u,
    0xffu,
    0x58u,
    0x90u,
    0x5au,
    0x90u,
    0xa2u,
    0x6bu,
    0xdeu,
    0x77u,
    0xf7u,
    0x4eu,
    0x76u,
    0x68u,
    0xa3u,
    0xd0u,
};

inline constexpr const char* kExpectedRuntimeControlSchemaRootHex
    = "75f863b64a7a1ff9218aad50d05e13abcd3c345f0033480faa560c21e6c38058";

inline constexpr std::array<std::uint8_t, 32> kExpectedRuntimeControlSchemaRoot = {
    0x75u,
    0xf8u,
    0x63u,
    0xb6u,
    0x4au,
    0x7au,
    0x1fu,
    0xf9u,
    0x21u,
    0x8au,
    0xadu,
    0x50u,
    0xd0u,
    0x5eu,
    0x13u,
    0xabu,
    0xcdu,
    0x3cu,
    0x34u,
    0x5fu,
    0x00u,
    0x33u,
    0x48u,
    0x0fu,
    0xaau,
    0x56u,
    0x0cu,
    0x21u,
    0xe6u,
    0xc3u,
    0x80u,
    0x58u,
};

}  // namespace lcn::qt_host
