if (BUILD_TESTING AND NOT WIN32)
    if (APPLE OR LINUX)
        ladybird_python_test(test-devtools-catch-up-layout.py ARGS $<TARGET_FILE:ladybird>)
        ladybird_python_test(test-devtools-client-follows-the-tab.py ARGS $<TARGET_FILE:ladybird>)
        ladybird_python_test(test-iframe-console.py ARGS $<TARGET_FILE:ladybird>)
        ladybird_python_test(test-message-port-collection.py ARGS $<TARGET_FILE:WebDriver>)
        ladybird_python_test(test-shared-stylesheet-memory.py ARGS $<TARGET_FILE:WebDriver> TIMEOUT 180)
        ladybird_python_test(test-user-agent-preset-reaches-child-frames.py ARGS $<TARGET_FILE:ladybird>)
        ladybird_python_test(test-webdriver-browser-crash-recovery.py ARGS $<TARGET_FILE:WebDriver>)
        ladybird_python_test(test-webdriver-compositor-reconnect.py ARGS $<TARGET_FILE:WebDriver>)
        ladybird_python_test(test-webdriver-crash-report.py ARGS $<TARGET_FILE:WebDriver>)
        ladybird_python_test(test-webdriver-worker-terminated-while-starting.py ARGS $<TARGET_FILE:WebDriver>)
        ladybird_python_test(test-window-size-reaches-every-page.py ARGS $<TARGET_FILE:ladybird>)
        ladybird_python_test(test-worker-error-console.py ARGS $<TARGET_FILE:ladybird>)

        foreach(helper IN ITEMS Compositor ImageDecoder RequestServer)
            ladybird_python_test(test-webdriver-crash-report.py
                NAME Test${helper}CrashReport
                ARGS $<TARGET_FILE:WebDriver> --process ${helper}
            )
        endforeach()
    endif()

    ladybird_python_test(test-webdriver-bidi.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-content-blockers.py ARGS $<TARGET_FILE:WebDriver> TIMEOUT 180)
    ladybird_python_test(test-webdriver-delete-session.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-error-keep-alive.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-force-dark.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-location-policy.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-microphone-policy.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-notifications-policy.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-permissions-settings.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-search-engine-settings.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-set-permission.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-settings-changes.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-site-zoom.py ARGS $<TARGET_FILE:WebDriver>)
    ladybird_python_test(test-webdriver-web-ui-pages-share-a-process.py ARGS $<TARGET_FILE:WebDriver>)

    ladybird_python_test(test-webdriver-session-history.py
        ARGS $<TARGET_FILE:WebDriver>
        ENVIRONMENT "XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/session-history-data"
    )
    set_tests_properties(TestWebDriverContentBlockers PROPERTIES TIMEOUT 180)

    if (APPLE OR LINUX)
        add_test(
            NAME TestWebDriverContentBlockerValidatorLoss
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-content-blocker-validator-loss.py $<TARGET_FILE:WebDriver>
        )
        set_tests_properties(TestWebDriverContentBlockerValidatorLoss PROPERTIES TIMEOUT 120)
    endif()

    add_test(
        NAME TestWebDriverContentBlockerWebSocket
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-content-blocker-websocket.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverContentBlockerWebSocket PROPERTIES TIMEOUT 180)
    add_test(
        NAME TestWebDriverContentBlockerPopup
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-content-blocker-popup.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverContentBlockerPopup PROPERTIES TIMEOUT 180)

    add_test(
        NAME TestWebDriverCustomizationManagerSmoke
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-customization-manager-smoke.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverCustomizationManagerSmoke PROPERTIES TIMEOUT 60)

    add_test(
        NAME TestWebDriverCustomizationLess
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-customization-less.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverCustomizationLess PROPERTIES TIMEOUT 240)

    if (LINUX)
        add_test(
            NAME TestWebDriverCustomizationStylus
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-customization-stylus.py $<TARGET_FILE:WebDriver>
        )
        set_tests_properties(TestWebDriverCustomizationStylus PROPERTIES TIMEOUT 240)
    endif()

    add_test(
        NAME TestWebDriverUserCSSImageBudget
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-usercss-image-budget.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverUserCSSImageBudget PROPERTIES TIMEOUT 90)

    add_test(
        NAME TestWebDriverCustomizationMatchPreview
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-customization-match-preview.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverCustomizationMatchPreview PROPERTIES TIMEOUT 45)

    add_test(
        NAME TestWebDriverContentBlockerCosmetics
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-content-blocker-cosmetics.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverContentBlockerCosmetics PROPERTIES TIMEOUT 180)

    add_test(
        NAME TestWebDriverDashboard
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-dashboard.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverDashboard PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverGestureSettings
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-gesture-settings.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverGestureSettings PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverSearchEngineSettings
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-search-engine-settings.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverSearchEngineSettings PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverSettingsChanges
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-settings-changes.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverSettingsChanges PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverWebUIPagesShareAProcess
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-web-ui-pages-share-a-process.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverWebUIPagesShareAProcess PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverSessionHistory
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-session-history.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverSessionHistory PROPERTIES TIMEOUT 120 ENVIRONMENT "XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/session-history-data")

    add_test(
        NAME TestWebDriverSiteZoom
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-site-zoom.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverSiteZoom PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverForceDark
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-force-dark.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverForceDark PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverBiDi
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-bidi.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverBiDi PROPERTIES TIMEOUT 120)

    add_test(
        NAME TestWebDriverIdentityRayImport
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-identity-ray-import.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverIdentityRayImport PROPERTIES TIMEOUT 180)

    add_test(
        NAME TestWebDriverErrorKeepAlive
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-error-keep-alive.py $<TARGET_FILE:WebDriver>
    )
    set_tests_properties(TestWebDriverErrorKeepAlive PROPERTIES TIMEOUT 120)
endif()

if (BUILD_BROWSER_TESTS_ONLY)
    return()
endif()

ladybird_test_suite(LibWebView)

set(TEST_SOURCES
    TestAccessibilityTreeManager.cpp
    TestAudioServerActivity.cpp
    TestAutocompleteMuxer.cpp
    TestAutocompleteRanker.cpp
    TestBackgroundNetworking.cpp
    TestCanonicalBrowsingContextGroup.cpp
    TestCookieJar.cpp
    TestContentBlockingCatalog.cpp
    TestBookmarkStackPlan.cpp
    TestContentBlockingSettings.cpp
    TestContentBlockingLog.cpp
    TestContentBlockerPicker.cpp
    TestScriptletAdmission.cpp
    TestDashboardStore.cpp
    TestCrashReportDiagnostics.cpp
    TestCustomizationExecutionRegistry.cpp
    TestCustomizationDocumentScriptSnapshot.cpp
    TestCustomizationDependencyPlan.cpp
    TestCustomizationDependencyBatch.cpp
    TestCustomizationRuntimePolicy.cpp
    TestCustomizationManager.cpp
    TestCustomizationValueBroker.cpp
    TestCustomizationStore.cpp
    TestCustomizationURLMatcher.cpp
    TestDownloadSegmentation.cpp
    TestDownloadStore.cpp
    TestDynamicContentBlockingRules.cpp
    TestExternalURLHandler.cpp
    TestFaviconStore.cpp
    TestForceDarkSettings.cpp
    TestHelperProcessEnvironment.cpp
    TestHistoryStore.cpp
    TestHSTSStore.cpp
    TestIdentityProfile.cpp
    TestIdentityPolicy.cpp
    TestGoogleIdentityConfiguration.cpp
    TestGoogleConfigurationImport.cpp
    TestRayConfigurationImport.cpp
    TestIdentityNativeTemplate.cpp
    TestIdentityNavigatorOverrides.cpp
    TestIdentityPolicyConfigurationCodec.cpp
    TestIdentityPolicyStore.cpp
    TestIdentityDocumentResolver.cpp
    TestUserCSSMetadata.cpp
    TestUserCSSSections.cpp
    TestGestureSettings.cpp
    TestLingeringIndicator.cpp
    TestNavigationLoader.cpp
    TestNotificationAttribution.cpp
    TestNotificationFreedesktopArguments.cpp
    TestOmnibox.cpp
    TestPermissionManager.cpp
    TestPictureInPictureWindow.cpp
    TestProfile.cpp
    TestSessionHistory.cpp
    TestSessionHistoryTraversalQueue.cpp
    TestSiteCompatibilityDataLoading.cpp
    TestStartupSettings.cpp
    TestStorageAreaRegistry.cpp
    TestStorageJar.cpp
    TestStorageWriteBarrier.cpp
    TestTabIndicators.cpp
    TestTabPerformanceStats.cpp
    TestTabActivitySnapshot.cpp
    TestTabCaptureReadiness.cpp
    TestTabFormCaptureTicket.cpp
    TestTabModel.cpp
    TestTraversableCloseBarrier.cpp
    TestTabHibernationPolicy.cpp
    TestTabFormRestoreSnapshot.cpp
    TestTabFormRestoreTargetMatcher.cpp
    TestTabModelSnapshot.cpp
    TestViewportScrollCapture.cpp
    TestUserscriptMetadata.cpp
    TestWebDriverBiDiNetwork.cpp
    TestWebViewURL.cpp
)

if (APPLE OR LINUX)
    list(APPEND TEST_SOURCES
        TestCrashReport.cpp
        TestCrashReportReview.cpp
        TestCrashReportStore.cpp
        TestFontService.cpp
        TestRendererFontService.cpp
    )
endif()

if (APPLE)
    list(APPEND TEST_SOURCES TestProcessReaper.cpp)
endif()

if (LINUX)
    list(APPEND TEST_SOURCES TestProcessMonitor.cpp)
    list(APPEND TEST_SOURCES TestHibernationProcessHandle.cpp)
    list(APPEND TEST_SOURCES TestAudioDaemonSocket.cpp)
endif()

if (APPLE AND NOT IOS)
    target_link_libraries(TestLibWebView PRIVATE LibWebSocket OpenSSL::Crypto OpenSSL::SSL)
    target_sources(TestLibWebView PRIVATE
        TestWebDriverMachBootstrap.cpp
        "${LADYBIRD_SOURCE_DIR}/Services/WebDriver/BiDiSession.cpp"
        "${LADYBIRD_SOURCE_DIR}/Services/WebDriver/BrowserConnection.cpp"
        "${LADYBIRD_SOURCE_DIR}/Services/WebDriver/Client.cpp"
        "${LADYBIRD_SOURCE_DIR}/Services/WebDriver/Session.cpp"
        "${LADYBIRD_SOURCE_DIR}/Services/WebDriver/WebSocket.cpp"
    )
    target_include_directories(TestLibWebView PRIVATE "${LADYBIRD_SOURCE_DIR}/Services" "${CMAKE_BINARY_DIR}/Services")
    set_tests_properties(TestLibWebView PROPERTIES TIMEOUT 120)
endif()

foreach(source IN LISTS TEST_SOURCES)
    set(test_libraries LibDatabase LibWebView LibURL)
    if (source STREQUAL "TestDynamicContentBlockingRules.cpp" OR source STREQUAL "TestContentBlockingSettings.cpp" OR source STREQUAL "TestCustomizationURLMatcher.cpp" OR source STREQUAL "TestCustomizationDocumentScriptSnapshot.cpp" OR source STREQUAL "TestCustomizationRuntimePolicy.cpp" OR source STREQUAL "TestIdentityDocumentResolver.cpp" OR source STREQUAL "TestTabActivitySnapshot.cpp" OR source STREQUAL "TestTabCaptureReadiness.cpp" OR source STREQUAL "TestTabFormCaptureTicket.cpp" OR source STREQUAL "TestTabFormRestoreSnapshot.cpp" OR source STREQUAL "TestTabFormRestoreTargetMatcher.cpp" OR source STREQUAL "TestUserCSSMetadata.cpp" OR source STREQUAL "TestUserCSSSections.cpp" OR source STREQUAL "TestViewportScrollCapture.cpp")
        list(APPEND test_libraries LibWebCommon)
    endif()
    if (source STREQUAL "TestProfile.cpp" OR source STREQUAL "TestDownloadSegmentation.cpp" OR source STREQUAL "TestCustomizationRuntimePolicy.cpp")
        list(APPEND test_libraries LibHTTP)
    endif()
    if (source STREQUAL "TestStorageJar.cpp" OR source STREQUAL "TestCustomizationStore.cpp")
        list(APPEND test_libraries LibCrypto)
    endif()
    if (source STREQUAL "TestAudioServerAudibility.cpp")
        list(APPEND test_libraries LibAudio LibIPC)
    endif()
    if (source STREQUAL "TestFontService.cpp")
        list(APPEND test_libraries LibFileSystem LibIPC LibGfx)
    endif()
    if (source STREQUAL "TestRendererFontService.cpp")
        list(APPEND test_libraries LibCompositing LibGfx LibIPC LibThreading)
    endif()
    ladybird_test("${source}" LibWebView LIBS ${test_libraries})
endforeach()

target_compile_definitions(TestContentBlockingSettings PRIVATE TEST_RESOURCE_ROOT="${LADYBIRD_SOURCE_DIR}/Base/res")

# Used by the full Qt browser restore fixture; it is not installed with Ladybird.
add_executable(SeedQtTabSession SeedQtTabSession.cpp)
target_link_libraries(SeedQtTabSession PRIVATE AK LibCore LibDatabase LibMain LibURL LibWebView)

if (TARGET TestProcessReaper)
    add_dependencies(TestProcessReaper ProcessReaper)
endif()

if (NOT WIN32)
    set(HEADLESS_TEST_SOURCES
        TestApplicationDestruction.cpp
        TestAutocomplete.cpp
        TestBeforeUnload.cpp
        TestBrowserHistoryTraversal.cpp
        TestCrashOverlay.cpp
        TestCrashReportSubmission.cpp
        TestFavicon.cpp
        TestFileDownloader.cpp
        TestFocusWithoutSystemFocus.cpp
        TestGamepadExposure.cpp
        TestImageDecoderIsolation.cpp
        TestInputMethodState.cpp
        TestInspectDOMTree.cpp
        TestLinkHoverStatus.cpp
        TestNavigationDownloads.cpp
        TestPictureInPictureUserActivation.cpp
        TestPictureInPictureWindowControls.cpp
        TestPictureInPictureWindowLifetime.cpp
        TestRendererAttentionClaims.cpp
        TestRendererCookieAccess.cpp
        TestRendererOriginClaims.cpp
        TestRendererViolationReports.cpp
        TestRequestServerClientSessions.cpp
        TestRequestServerDiskCaches.cpp
        TestShadowTreeTooltipsAndLinks.cpp
        TestSharedWorkerHost.cpp
        TestTitleElementChanges.cpp
        TestUserActivation.cpp
        TestViewSource.cpp
        TestWebCompatReport.cpp
    )
    list(APPEND TEST_SOURCES ${HEADLESS_TEST_SOURCES})
endif()

target_sources(TestLibWebView PRIVATE ${TEST_SOURCES})
target_link_libraries(TestLibWebView PRIVATE LibAudio LibCompositing LibDatabase LibGamepad LibGC LibGfx LibHTTP LibIPC LibRequests LibThreading LibURL LibWeb LibWebCommon LibWebView)

if (APPLE)
    add_dependencies(TestLibWebView ProcessReaper)
endif()

if (LINUX)
    include(audio)
    if (LADYBIRD_AUDIO_BACKEND STREQUAL "PULSE")
        set_property(SOURCE TestAudioDaemonSocket.cpp APPEND PROPERTY COMPILE_DEFINITIONS HAVE_PULSEAUDIO=1)
    endif()
endif()

if ((APPLE OR LINUX) AND cpptrace_FOUND AND LADYBIRD_ENABLE_CPPTRACE)
    set_property(SOURCE TestCrashReport.cpp APPEND PROPERTY COMPILE_DEFINITIONS TEST_HAS_CPPTRACE=1)
endif()

if (LINUX AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    add_library(CrashReportLateLibrary SHARED CrashReportLateLibrary.cpp)
    add_dependencies(TestLibWebView CrashReportLateLibrary)
    set_property(SOURCE TestCrashReport.cpp APPEND PROPERTY COMPILE_DEFINITIONS TEST_CRASH_REPORT_LATE_LIBRARY="$<TARGET_FILE:CrashReportLateLibrary>")
    target_link_libraries(TestLibWebView PRIVATE ${CMAKE_DL_LIBS})
endif()

if (APPLE OR LINUX)
    foreach(panic_strategy abort unwind)
        set(rust_test_library "${CMAKE_CURRENT_BINARY_DIR}/librust_crash_report_${panic_strategy}.a")
        set(ARG_CRATE_NAME "rust_crash_report_${panic_strategy}")
        add_custom_command(OUTPUT "${rust_test_library}"
            COMMAND ${CMAKE_COMMAND} -E env "CARGO_PKG_NAME=${ARG_CRATE_NAME}"
                ${RUST_RUSTC} --edition=2024 --crate-type=staticlib --crate-name=${ARG_CRATE_NAME}
                -Cpanic=${panic_strategy} -Cdebuginfo=1
                "${CMAKE_CURRENT_SOURCE_DIR}/RustCrashReport.rs" -o "${rust_test_library}"
            DEPENDS RustCrashReport.rs "${LADYBIRD_SOURCE_DIR}/Libraries/RustPanic.rs"
            VERBATIM)
        add_custom_target(${ARG_CRATE_NAME}_build DEPENDS "${rust_test_library}")
        ladybird_test(TestRustCrashReport.cpp LibWebView NAME TestRustCrashReport_${panic_strategy}
            LIBS LibWebView "${rust_test_library}")
        if (LINUX AND panic_strategy STREQUAL "unwind")
            # Keep the fixture's Rust standard library private to the test executable. Exported, it would take the
            # place of the copies in Ladybird's shared libraries, which then install their panic hooks into it.
            get_filename_component(rust_test_library_name "${rust_test_library}" NAME)
            target_link_options(TestRustCrashReport_${panic_strategy} PRIVATE "LINKER:--exclude-libs,${rust_test_library_name}")
        endif()
        set_tests_properties(TestRustCrashReport_${panic_strategy} PROPERTIES TIMEOUT 60)
        add_dependencies(TestRustCrashReport_${panic_strategy} ${ARG_CRATE_NAME}_build)
        if (panic_strategy STREQUAL "unwind")
            target_compile_definitions(TestRustCrashReport_${panic_strategy} PRIVATE TEST_RUST_UNWIND=1)
        endif()
        if (cpptrace_FOUND AND LADYBIRD_ENABLE_CPPTRACE)
            target_compile_definitions(TestRustCrashReport_${panic_strategy} PRIVATE TEST_HAS_CPPTRACE=1)
        endif()
    endforeach()
endif()


if (NOT WIN32)
    target_sources(TestLibWebView PRIVATE HeadlessTest.cpp)
    target_link_libraries(TestLibWebView PRIVATE LibCrypto LibDiff LibImageDecoders LibImageDecoderClient LibJS)
    add_dependencies(TestLibWebView ladybird_build_resource_files ${ladybird_helper_processes})
    set_tests_properties(TestLibWebView PROPERTIES TIMEOUT 1800 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    if (APPLE)
        target_compile_definitions(TestApplicationDestruction PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestAutocomplete TestAutocomplete.cpp)
    add_dependencies(TestAutocomplete ${ladybird_helper_processes})
    target_link_libraries(TestAutocomplete PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestAutocomplete PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestFavicon TestFavicon.cpp)
    add_dependencies(TestFavicon ${ladybird_helper_processes})
    target_link_libraries(TestFavicon PRIVATE AK LibCore LibFileSystem LibGfx LibIPC LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestFavicon PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestFileDownloader TestFileDownloader.cpp)
    add_dependencies(TestFileDownloader ${ladybird_helper_processes})
    target_link_libraries(TestFileDownloader PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibHTTP LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibThreading LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestFileDownloader PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestCrashOverlay TestCrashOverlay.cpp)
    add_dependencies(TestCrashOverlay ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestCrashOverlay PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestCrashOverlay PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestBrowserHistoryTraversal TestBrowserHistoryTraversal.cpp)
    add_dependencies(TestBrowserHistoryTraversal ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestBrowserHistoryTraversal PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibHTTP LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestBrowserHistoryTraversal PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestCustomizationSnapshotIssueIntegration TestCustomizationSnapshotIssueIntegration.cpp)
    add_dependencies(TestCustomizationSnapshotIssueIntegration ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestCustomizationSnapshotIssueIntegration PRIVATE AK LibCore LibDatabase LibDiff LibFileSystem LibGfx LibHTTP LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebCommon LibWebView)
    if (APPLE)
        target_compile_definitions(TestCustomizationSnapshotIssueIntegration PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestBeforeUnload TestBeforeUnload.cpp)
    add_dependencies(TestBeforeUnload ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestBeforeUnload PRIVATE AK LibCore LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestBeforeUnload PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestInputMethodState TestInputMethodState.cpp)
    add_dependencies(TestInputMethodState ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestInputMethodState PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestInputMethodState PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestLinkHoverStatus TestLinkHoverStatus.cpp)
    add_dependencies(TestLinkHoverStatus ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestLinkHoverStatus PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestLinkHoverStatus PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestUserActivation TestUserActivation.cpp)
    add_dependencies(TestUserActivation ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestUserActivation PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestUserActivation PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestPictureInPictureUserActivation TestPictureInPictureUserActivation.cpp)
    add_dependencies(TestPictureInPictureUserActivation ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestPictureInPictureUserActivation PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestPictureInPictureUserActivation PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestPictureInPictureWindowControls TestPictureInPictureWindowControls.cpp)
    add_dependencies(TestPictureInPictureWindowControls ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestPictureInPictureWindowControls PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestPictureInPictureWindowControls PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestPictureInPictureWindowLifetime TestPictureInPictureWindowLifetime.cpp)
    add_dependencies(TestPictureInPictureWindowLifetime ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestPictureInPictureWindowLifetime PRIVATE AK LibCore LibFileSystem LibGfx LibIPC LibMain LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestPictureInPictureWindowLifetime PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestWebCompatReportPage TestWebCompatReportPage.cpp)
    add_dependencies(TestWebCompatReportPage ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestWebCompatReportPage PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestWebCompatReportPage PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestShadowTreeTooltipsAndLinks TestShadowTreeTooltipsAndLinks.cpp)
    add_dependencies(TestShadowTreeTooltipsAndLinks ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestShadowTreeTooltipsAndLinks PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestShadowTreeTooltipsAndLinks PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestCompositorInputRouting TestCompositorInputRouting.cpp)
    add_dependencies(TestCompositorInputRouting ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestCompositorInputRouting PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestCompositorInputRouting PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()
    add_executable(TestRendererCookieAccess TestRendererCookieAccess.cpp)
    add_dependencies(TestRendererCookieAccess ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestRendererCookieAccess PRIVATE AK LibCore LibFileSystem LibGfx LibHTTP LibIPC LibMain LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestRendererCookieAccess PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestRendererOriginClaims TestRendererOriginClaims.cpp)
    add_dependencies(TestRendererOriginClaims ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestRendererOriginClaims PRIVATE AK LibCore LibFileSystem LibGfx LibHTTP LibIPC LibMain LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestRendererOriginClaims PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestImageDecoderIsolation TestImageDecoderIsolation.cpp)
    add_dependencies(TestImageDecoderIsolation ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestImageDecoderIsolation PRIVATE AK LibCore LibFileSystem LibGfx LibIPC LibMain LibWebView)
    if (APPLE)
        target_compile_definitions(TestImageDecoderIsolation PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestCrashReportSubmission TestCrashReportSubmission.cpp)
    add_dependencies(TestCrashReportSubmission ${ladybird_helper_processes})
    target_link_libraries(TestCrashReportSubmission PRIVATE AK LibCore LibCrypto LibFileSystem LibIPC LibMain LibWebView)
    if (APPLE)
        target_compile_definitions(TestCrashReportSubmission PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestWebCompatReport TestWebCompatReport.cpp)
    add_dependencies(TestWebCompatReport ${ladybird_helper_processes})
    target_link_libraries(TestWebCompatReport PRIVATE AK LibCore LibCrypto LibFileSystem LibIPC LibMain LibURL LibWebView)
    if (APPLE)
        target_compile_definitions(TestWebCompatReport PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    add_executable(TestRequestServerClientSessions TestRequestServerClientSessions.cpp)
    add_dependencies(TestRequestServerClientSessions ${ladybird_helper_processes})
    target_link_libraries(TestRequestServerClientSessions PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestRequestServerClientSessions PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()

    if (LINUX)
        add_executable(TestUserCSSCompilerDispatcher TestUserCSSCompilerDispatcher.cpp)
        add_dependencies(TestUserCSSCompilerDispatcher ladybird_build_resource_files Compositor RequestServer UserCSSCompiler)
        target_link_libraries(TestUserCSSCompilerDispatcher PRIVATE AK LibCore LibFileSystem LibIPC LibMain LibWebView)
    endif()

    add_executable(TestTabPerformanceMonitor TestTabPerformanceMonitor.cpp)
    add_dependencies(TestTabPerformanceMonitor ladybird_build_resource_files ${ladybird_helper_processes})
    target_link_libraries(TestTabPerformanceMonitor PRIVATE AK LibCore LibDiff LibFileSystem LibGfx LibImageDecoders LibImageDecoderClient LibIPC LibJS LibMain LibRequests LibURL LibWeb LibWebView)
    if (APPLE)
        target_compile_definitions(TestTabPerformanceMonitor PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
        target_compile_definitions(TestLibWebView PRIVATE LADYBIRD_BINARY_PATH="$<TARGET_FILE_DIR:ladybird>")
    endif()
endif()

if (BUILD_TESTING AND NOT WIN32)
    add_test(NAME TestBuildInformation COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-build-information.py)
    add_test(
        NAME TestWebDriverBiDiCleanup
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-webdriver-bidi-cleanup.py
    )
    set_tests_properties(TestWebDriverBiDiCleanup PROPERTIES TIMEOUT 30)

    add_test(NAME TestAutocomplete COMMAND $<TARGET_FILE:TestAutocomplete>)
    set_tests_properties(TestAutocomplete PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestFavicon COMMAND $<TARGET_FILE:TestFavicon>)
    set_tests_properties(TestFavicon PROPERTIES TIMEOUT 120 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestFileDownloader COMMAND $<TARGET_FILE:TestFileDownloader>)
    set_tests_properties(TestFileDownloader PROPERTIES TIMEOUT 120 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestCrashOverlay COMMAND $<TARGET_FILE:TestCrashOverlay>)
    set_tests_properties(TestCrashOverlay PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestBrowserHistoryTraversal COMMAND $<TARGET_FILE:TestBrowserHistoryTraversal>)
    set_tests_properties(TestBrowserHistoryTraversal PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestCustomizationSnapshotIssueIntegration COMMAND $<TARGET_FILE:TestCustomizationSnapshotIssueIntegration>)
    set_tests_properties(TestCustomizationSnapshotIssueIntegration PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestBeforeUnload COMMAND $<TARGET_FILE:TestBeforeUnload>)
    set_tests_properties(TestBeforeUnload PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestInputMethodState COMMAND $<TARGET_FILE:TestInputMethodState>)
    set_tests_properties(TestInputMethodState PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestLinkHoverStatus COMMAND $<TARGET_FILE:TestLinkHoverStatus>)
    set_tests_properties(TestLinkHoverStatus PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestUserActivation COMMAND $<TARGET_FILE:TestUserActivation>)
    set_tests_properties(TestUserActivation PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestPictureInPictureUserActivation COMMAND $<TARGET_FILE:TestPictureInPictureUserActivation>)
    set_tests_properties(TestPictureInPictureUserActivation PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestPictureInPictureWindowControls COMMAND $<TARGET_FILE:TestPictureInPictureWindowControls>)
    set_tests_properties(TestPictureInPictureWindowControls PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestPictureInPictureWindowLifetime COMMAND $<TARGET_FILE:TestPictureInPictureWindowLifetime>)
    set_tests_properties(TestPictureInPictureWindowLifetime PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestWebCompatReportPage COMMAND $<TARGET_FILE:TestWebCompatReportPage>)
    set_tests_properties(TestWebCompatReportPage PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestShadowTreeTooltipsAndLinks COMMAND $<TARGET_FILE:TestShadowTreeTooltipsAndLinks>)
    set_tests_properties(TestShadowTreeTooltipsAndLinks PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})

    add_test(NAME TestCompositorInputRouting COMMAND $<TARGET_FILE:TestCompositorInputRouting>)
    set_tests_properties(TestCompositorInputRouting PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestRendererCookieAccess COMMAND $<TARGET_FILE:TestRendererCookieAccess>)
    set_tests_properties(TestRendererCookieAccess PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestRendererOriginClaims COMMAND $<TARGET_FILE:TestRendererOriginClaims>)
    set_tests_properties(TestRendererOriginClaims PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestImageDecoderIsolation COMMAND $<TARGET_FILE:TestImageDecoderIsolation>)
    set_tests_properties(TestImageDecoderIsolation PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestCrashReportSubmission COMMAND $<TARGET_FILE:TestCrashReportSubmission>)
    set_tests_properties(TestCrashReportSubmission PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestWebCompatReport COMMAND $<TARGET_FILE:TestWebCompatReport>)
    set_tests_properties(TestWebCompatReport PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    add_test(NAME TestRequestServerClientSessions COMMAND $<TARGET_FILE:TestRequestServerClientSessions>)
    set_tests_properties(TestRequestServerClientSessions PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    if (LINUX)
        add_test(NAME TestUserCSSCompilerDispatcher COMMAND $<TARGET_FILE:TestUserCSSCompilerDispatcher>)
        set_tests_properties(TestUserCSSCompilerDispatcher PROPERTIES TIMEOUT 120 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    endif()
    add_test(NAME TestTabPerformanceMonitor COMMAND $<TARGET_FILE:TestTabPerformanceMonitor>)
    set_tests_properties(TestTabPerformanceMonitor PROPERTIES TIMEOUT 60 ENVIRONMENT LADYBIRD_SOURCE_DIR=${LADYBIRD_SOURCE_DIR})
    ladybird_python_test(test-build-information.py)
    ladybird_python_test(test-webdriver-bidi-cleanup.py TIMEOUT 30)
endif()
