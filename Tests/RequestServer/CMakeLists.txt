ladybird_test_suite(RequestServer)

set(TEST_SOURCES
    ResourceSubstitutionMap.cpp
    TestAIA.cpp
    TestAlternativeServices.cpp
    TestContentCodingRetry.cpp
    TestCookieResponses.cpp
    TestDiskCacheWaiters.cpp
    TestNetworkUsage.cpp
    TestProxyHostResolution.cpp
    TestRequestTimingInfo.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/RequestServer/AIA.cpp
)

if (LINUX)
    list(APPEND TEST_SOURCES TestResourceMapSandbox.cpp)
endif()

if (NOT WIN32)
    list(APPEND TEST_SOURCES TestCertificateExceptions.cpp TestHTTP2ConnectionSpecificFields.cpp)
endif()

target_sources(TestRequestServer PRIVATE ${TEST_SOURCES})
target_link_libraries(TestRequestServer PRIVATE requestserverservice LibCrypto OpenSSL::Crypto OpenSSL::SSL CURL::libcurl LibThreading)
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
