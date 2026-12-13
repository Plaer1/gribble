# NB: The service is tested by the unit tests of its crate. What is tested here is the sandbox that its entry point
#     applies.
if (NOT LINUX)
    return()
endif()

ladybird_test_suite(RequestServer)

target_sources(TestRequestServer PRIVATE
    TestCertificateBundle.cpp
    TestResourceMapSandbox.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/RequestServer/CertificateBundleLinux.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/RequestServer/SandboxLinux.cpp
)
target_link_libraries(TestRequestServer PRIVATE LibSandbox CURL::libcurl OpenSSL::Crypto OpenSSL::SSL)
target_include_directories(TestRequestServer PRIVATE ${LADYBIRD_SOURCE_DIR}/Services)

ladybird_test(TestResponseBodyFilterBuffer.cpp RequestServer LIBS LibRequests)

if (LINUX)
    ladybird_test(TestBrowserNavigationRequest.cpp RequestServer LIBS LibCore LibHTTP LibIPC LibRequests LibURL)
    add_dependencies(TestBrowserNavigationRequest RequestServer)
endif()
