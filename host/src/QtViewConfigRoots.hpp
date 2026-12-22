#pragma once
// QtViewConfigRoots.hpp: exact 32-byte schema commitment roots and pinned commitment identifiers for
// `schema/qt_view_config.cddl` (`qt_view.config`) and `logos.runtime_control` (INTERFACE §5.2,
// RC vtable v5 `schema_root`), recomputed by `tests/names/config_roots_ref.nim` against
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
    = "7cef5097fe2df53402f4cc77d0164022a62484b4edcf410e25f67e936c4df830";

inline constexpr std::array<std::uint8_t, 32> kExpectedRuntimeControlSchemaRoot = {
    0x7cu,
    0xefu,
    0x50u,
    0x97u,
    0xfeu,
    0x2du,
    0xf5u,
    0x34u,
    0x02u,
    0xf4u,
    0xccu,
    0x77u,
    0xd0u,
    0x16u,
    0x40u,
    0x22u,
    0xa6u,
    0x24u,
    0x84u,
    0xb4u,
    0xedu,
    0xcfu,
    0x41u,
    0x0eu,
    0x25u,
    0xf6u,
    0x7eu,
    0x93u,
    0x6cu,
    0x4du,
    0xf8u,
    0x30u,
};

}  // namespace lcn::qt_host
