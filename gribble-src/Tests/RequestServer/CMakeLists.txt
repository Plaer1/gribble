# NB: The service is tested by the unit tests of its crate. What is tested here is the sandbox that its entry point
#     applies.
if (NOT LINUX)
    return()
endif()

ladybird_test_suite(RequestServer)

target_sources(TestRequestServer PRIVATE
    TestResourceMapSandbox.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/RequestServer/SandboxLinux.cpp
)
target_link_libraries(TestRequestServer PRIVATE LibSandbox CURL::libcurl OpenSSL::Crypto OpenSSL::SSL)
target_include_directories(TestRequestServer PRIVATE ${LADYBIRD_SOURCE_DIR}/Services)

ladybird_test(TestResponseBodyFilterBuffer.cpp RequestServer LIBS LibRequests)
ladybird_test(TestExportImport.cpp RequestServer LIBS requestserverservice)
target_sources(TestExportImport PRIVATE ResourceSubstitutionMap.cpp)
target_include_directories(TestExportImport PRIVATE ${LADYBIRD_SOURCE_DIR}/Services)

ladybird_test(TestSiteBinding.cpp RequestServer LIBS requestserverservice)
target_sources(TestSiteBinding PRIVATE ResourceSubstitutionMap.cpp)
target_include_directories(TestSiteBinding PRIVATE ${LADYBIRD_SOURCE_DIR}/Services)

if (LINUX)
    ladybird_test(TestBrowserNavigationRequest.cpp RequestServer LIBS LibCore LibHTTP LibIPC LibRequests LibURL)
    add_dependencies(TestBrowserNavigationRequest RequestServer)
endif()
