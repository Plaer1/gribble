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

# Real-browser gesture input regression using a temporary profile and a local HTTP fixture.
qt_add_executable(TestBrowserWindowGestures
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestBrowserWindowGestures.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestBrowserWindowGestures PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestBrowserWindowGestures PRIVATE ladybird_impl)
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
target_link_libraries(TestCopyPageURLContextMenu PRIVATE ladybird_impl)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestCopyPageURLContextMenu PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestCopyPageURLContextMenu INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestCopyPageURLContextMenu ladybird)
# Explicitly run Tests/LibWebView/test-copy-page-url-context-menu.py with this binary.

# Actual native-tab consumer check for ordinary background loading and bulk dormant stacks.
# This remains manually invoked so its temporary profile and loopback HTTP receipts are explicit.
qt_add_executable(TestNativeTabConsumer
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestNativeTabConsumer.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestNativeTabConsumer PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestNativeTabConsumer PRIVATE ladybird_impl)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestNativeTabConsumer PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestNativeTabConsumer INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestNativeTabConsumer ladybird)
# Explicitly run Tests/UI/Qt/test-native-tab-consumer.py with this binary.

# Actual Hub-backed hibernation consumer check with exact journal/process-birth receipts.
# It remains manually invoked because it owns a temporary profile and loopback server.
qt_add_executable(TestHubHibernationConsumer
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestHubHibernationConsumer.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestHubHibernationConsumer PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestHubHibernationConsumer PRIVATE ladybird_impl)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestHubHibernationConsumer PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestHubHibernationConsumer INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestHubHibernationConsumer ladybird)
# Explicitly run Tests/UI/Qt/test-hub-hibernation-consumer.py with this binary.

# Browser-owned tab hibernation surface: policy facts, batch runs, auto-hibernate timer and wake paths.
# Manually invoked so its temporary profile and loopback fixture stay explicit.
qt_add_executable(TestBrowserWindowHibernation
    "${LADYBIRD_SOURCE_DIR}/Tests/UI/Qt/TestBrowserWindowHibernation.cpp"
    ${browser_window_test_absolute_sources}
)
set_target_properties(TestBrowserWindowHibernation PROPERTIES AUTOMOC ON AUTORCC ON AUTOUIC ON)
target_link_libraries(TestBrowserWindowHibernation PRIVATE ladybird_impl)
foreach(property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS)
    get_target_property(value ladybird ${property})
    if (value)
        set_property(TARGET TestBrowserWindowHibernation PROPERTY ${property} "${value}")
    endif()
endforeach()
qt_import_plugins(TestBrowserWindowHibernation INCLUDE Qt6::QOffscreenIntegrationPlugin)
add_dependencies(TestBrowserWindowHibernation ladybird)
# Explicitly run Tests/UI/Qt/test-browser-window-hibernation.py with this binary.
