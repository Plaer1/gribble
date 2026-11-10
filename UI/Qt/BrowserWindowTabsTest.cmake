# Run the production Qt frontend with a dedicated, noninstalled test entry point.
# Copy the target's source/configuration list so platform integration stays the same.
get_target_property(browser_window_test_sources ladybird SOURCES)
get_target_property(browser_window_test_source_dir ladybird SOURCE_DIR)
set(browser_window_test_absolute_sources)
foreach(source IN LISTS browser_window_test_sources)
    if (source STREQUAL "main.cpp")
        continue()
    endif()
    if (IS_ABSOLUTE "${source}" OR source MATCHES "^\\$<")
        list(APPEND browser_window_test_absolute_sources "${source}")
    else()
        list(APPEND browser_window_test_absolute_sources "${browser_window_test_source_dir}/${source}")
    endif()
endforeach()

qt_add_executable(TestBrowserWindowTabs
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestBrowserWindowTabs.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestBrowserWindowTabs PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
get_target_property(browser_window_test_libraries ladybird LINK_LIBRARIES)
target_link_libraries(TestBrowserWindowTabs PRIVATE ${browser_window_test_libraries})
# The focused transfer rollback fixture injects a SQLite trigger through a
# second Sessions connection, so it uses LibDatabase directly.
target_link_libraries(TestBrowserWindowTabs PRIVATE LibDatabase)
# The owned-navigation fixture queries RequestServer metadata directly and
# owns RequestClient references, so its test entry point links LibRequests.
target_link_libraries(TestBrowserWindowTabs PRIVATE LibRequests)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestBrowserWindowTabs PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestBrowserWindowTabs INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestBrowserWindowTabs ladybird SeedQtTabSession)
# Explicitly run Tests/UI/Qt/test-browser-window-tabs.py with this binary and
# SeedQtTabSession. The wrapper owns temporary profiles and localhost fixtures.

# Real-browser gesture input regression using a temporary profile and a local HTTP fixture.
qt_add_executable(TestBrowserWindowGestures
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestBrowserWindowGestures.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestBrowserWindowGestures PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestBrowserWindowGestures PRIVATE ${browser_window_test_libraries})
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestBrowserWindowGestures PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestBrowserWindowGestures INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestBrowserWindowGestures ladybird)
# Explicitly run Tests/UI/Qt/test-browser-window-gestures.py with this binary.

# Focused real-browser regression for the page-context Copy Page URL action.
# This is a separate, noninstalled entry point; run its wrapper manually so
# display-backed runs are never registered as automatic CTest tests.
qt_add_executable(TestCopyPageURLContextMenu
    "${LADYBIRD_SOURCE_DIR}/Tests/LibWebView/TestCopyPageURLContextMenu.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestCopyPageURLContextMenu PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestCopyPageURLContextMenu PRIVATE ${browser_window_test_libraries})
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestCopyPageURLContextMenu PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestCopyPageURLContextMenu INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestCopyPageURLContextMenu ladybird)
# Explicitly run Tests/LibWebView/test-copy-page-url-context-menu.py with this binary.

# Observation-only two-window fixture for the conservative hibernation facts
# boundary. This uses the production Qt application sources but is not
# registered with CTest because it owns a temporary browser profile.
qt_add_executable(TestTabHibernationFacts
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestTabHibernationFacts.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestTabHibernationFacts PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestTabHibernationFacts PRIVATE ${browser_window_test_libraries})
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestTabHibernationFacts PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestTabHibernationFacts INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestTabHibernationFacts ladybird)
# Run with a fresh temporary profile and QT_QPA_PLATFORM=offscreen.

# Real-browser hibernation and wake fixture with a temporary profile and local HTTP pages.
qt_add_executable(TestBrowserWindowHibernation
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestBrowserWindowHibernation.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestBrowserWindowHibernation PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestBrowserWindowHibernation PRIVATE ${browser_window_test_libraries})
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestBrowserWindowHibernation PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestBrowserWindowHibernation INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestBrowserWindowHibernation ladybird)
# Explicitly run Tests/UI/Qt/test-browser-window-hibernation.py with this binary.
