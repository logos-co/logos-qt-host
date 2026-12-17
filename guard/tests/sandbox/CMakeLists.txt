# The sandbox's regression test [G1164], from the port (logos-basecamp eb7995ea tests/sandbox), less the
# rows that read the port's own sources and the logos-qml-check cross-check, which stay there.

# The "evil" Qt QML plugin (attacker payload): a genuine Qt plugin with valid metadata, so Qt would
# dlopen() it when a qmldir 'plugin' directive resolves to it. Its constructor writes a sentinel file.
add_library(evil_plugin MODULE evil_plugin/evil_plugin.cpp)
target_link_libraries(evil_plugin PRIVATE Qt6::Core Qt6::Qml)
set_target_properties(evil_plugin PROPERTIES
  PREFIX "lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/evil")
if(APPLE)
  set_target_properties(evil_plugin PROPERTIES SUFFIX ".so")  # Qt's unix suffix probing
endif()

lcn_guard_test(tst_qml_sandbox)
target_compile_definitions(tst_qml_sandbox PRIVATE
  EVIL_PLUGIN_PATH="${CMAKE_CURRENT_BINARY_DIR}/evil/libevil_plugin.so"
  EVIL_APP_DIR="${CMAKE_CURRENT_SOURCE_DIR}/evil_app")
target_link_libraries(tst_qml_sandbox PRIVATE Qt6::GuiPrivate Qt6::QmlPrivate Qt6::Network)
add_dependencies(tst_qml_sandbox evil_plugin)

# Each slot its own process: Qt caches loaded QML plugins process-wide, so one slot's load could mask
# a later escape.
foreach(slot
    evilPluginReallyExecutes_whenUnsandboxed
    sandboxBlocksNativePlugin_relativePath
    sandboxBlocksNativePlugin_absolutePath
    sandboxAllowsPureQmlModule
    sandboxBlocksNativePlugin_unicodeSpaces
    sandboxBlocksNativePlugin_linkedQmldir
    sandboxSearchesPluginsOnlyBesideQmldir
    sandboxAllowsQmldirWithoutPlugin
    sandboxDeniesNetworkAccess
    sandboxDeniesFileSchemeNetworkRequest
    sandboxBlocksRemoteSchemeUrl
    sandboxBlocksFileOutsideRoots
    sandboxAllowsFileUnderInstallDir
    sandboxPassesThroughNonExistentProbe
    sandboxShadowsSharedLogosModules
    sandboxAllowsQrcScheme
    sandboxRefusesQtModulesOffTheList
    qt612sNewModulesAreRefused
    qtModuleFixturesLoadUnsandboxed
    sandboxBlocksQtModuleCreatedFromString
    sandboxAllowsQtImportsAppsUse
    xmlListModelIsOffTheExactList
    workerScriptIsHeldByTheInterceptorNotTheList
    aViewsWindowsRefuseDrops
    sandboxSupportsScopedInMemoryImages
    sandboxClampsRequestedSize
    sandboxDecodesAtDisplaySizeAndTurnsPhotosUpright
    sandboxEnforcesBudgetsAndRelease
    sandboxKeepsCompressedBytesAfterEviction
    sandboxRejectsMalformedImages
    sandboxImageItemLoadsThroughProvider
    sandboxSurvivesCancelReleaseAndTeardownMidLoad
    sandboxReturnsBudgetWhenEngineIsDestroyedMidLoad
    sandboxCancelFinishesTheResponseOnce
    sandboxDecodedBudgetIsNeverOverCommitted
    evilApp_allProbesBlocked
    evilApp_qmldirPluginImportRejected
    sandboxRefusesQtModulesThatHandPaths
    refusedQtModulesLoadUnsandboxed
    aPlantedViewCannotListOrWriteOutsideItsFolder
    aRefusedModuleTheProcessLoadedIsCaughtAtLoad
    anEngineWithTheRefusalRefusesTheSixModules
    qtFileWritesAreAKnownLimitReadsAreRefused
    aWorkersIncludeOfAnAddressIsRefused
    aViewCallThenAGarbageCollectionLeavesTheProcessUp
    qmlDebuggingStaysOff
    theOpenerAnswersFalseInEveryEngine
    theRefusingProviderPassesTheOtherCallsOn)
  add_test(NAME qml_sandbox.${slot} COMMAND tst_qml_sandbox ${slot})
  set_tests_properties(qml_sandbox.${slot} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endforeach()
