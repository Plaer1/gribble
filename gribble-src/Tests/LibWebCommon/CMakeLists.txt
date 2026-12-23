ladybird_test_suite(LibWebCommon)

set(TEST_SOURCES
    TestPageAppearance.cpp
    TestDocumentIdentity.cpp
    TestBrowserCommandCatalog.cpp
    TestMouseConfiguration.cpp
    TestBrowserNavigationRequestData.cpp
    TestDocumentScriptDescriptors.cpp
    TestPendingDocumentScriptSnapshotCache.cpp
    TestFormStructureObservation.cpp
    TestNavigationOwnedBody.cpp
    TestDownloadFilename.cpp
    TestCSSPixels.cpp
    TestConsoleOutputBuffer.cpp
    TestGamepadSharedState.cpp
    TestGamepadStateBuffer.cpp
    TestInsecureRequestsPolicy.cpp
    TestKeyEvent.cpp
    TestPermissionSnapshot.cpp
    TestPermissionsPolicy.cpp
    TestProhibitsMixedSecurityContexts.cpp
    TestRemoteViolationDirective.cpp
    TestRendererSeed.cpp
    TestServiceWorkerTypes.cpp
    TestSiteCompatibility.cpp
    TestStorageEndpoint.cpp
    TestStorageKey.cpp
    TestUserCSSVariables.cpp
    TestUserCSSResourcePolicy.cpp
    TestUserStyleBundle.cpp
    TestStrings.cpp
    TestWebDriverInputResponse.cpp
)

target_sources(TestLibWebCommon PRIVATE ${TEST_SOURCES})
target_link_libraries(TestLibWebCommon PRIVATE LibCrypto LibHTTP LibIPC LibThreading LibURL LibWebCommon)
