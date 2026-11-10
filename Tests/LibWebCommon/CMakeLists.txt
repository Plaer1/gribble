set(TEST_SOURCES
    TestDocumentIdentity.cpp
    TestBrowserNavigationRequestData.cpp
    TestDocumentScriptDescriptors.cpp
    TestPendingDocumentScriptSnapshotCache.cpp
    TestFormStructureObservation.cpp
    TestNavigationOwnedBody.cpp
    TestDownloadFilename.cpp
    TestCSSPixels.cpp
    TestGamepadSharedState.cpp
    TestGamepadStateBuffer.cpp
    TestInsecureRequestsPolicy.cpp
    TestKeyEvent.cpp
    TestPermissionsPolicy.cpp
    TestSiteCompatibility.cpp
    TestStorageEndpoint.cpp
    TestStorageKey.cpp
    TestUserCSSVariables.cpp
    TestUserCSSResourcePolicy.cpp
    TestUserStyleBundle.cpp
    TestStrings.cpp
    TestWebDriverInputResponse.cpp
)

foreach(source IN LISTS TEST_SOURCES)
    ladybird_test("${source}" LibWebCommon LIBS LibWebCommon)
endforeach()

target_link_libraries(TestSiteCompatibility PRIVATE LibURL)
target_link_libraries(TestBrowserNavigationRequestData PRIVATE LibURL LibHTTP LibCrypto)
target_link_libraries(TestNavigationOwnedBody PRIVATE LibIPC LibURL LibHTTP)
target_link_libraries(TestDownloadFilename PRIVATE LibURL LibHTTP)
target_link_libraries(TestFormStructureObservation PRIVATE LibIPC LibURL)
target_link_libraries(TestGamepadStateBuffer PRIVATE LibCore LibIPC)
target_link_libraries(TestInsecureRequestsPolicy PRIVATE LibIPC)
target_link_libraries(TestKeyEvent PRIVATE LibIPC)
target_link_libraries(TestPermissionsPolicy PRIVATE LibHTTP LibIPC LibURL)
target_link_libraries(TestStorageEndpoint PRIVATE LibIPC)
target_link_libraries(TestStorageKey PRIVATE LibURL)
target_link_libraries(TestUserStyleBundle PRIVATE LibURL)
