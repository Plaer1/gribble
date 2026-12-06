set(CMAKE_AUTOMOC OFF)
set(CMAKE_AUTORCC OFF)
set(CMAKE_AUTOUIC OFF)

set(SOURCES
    Compiler.cpp
    ConnectionFromClient.cpp
)

if (LINUX)
    list(APPEND SOURCES SandboxLinux.cpp)
elseif (APPLE)
    list(APPEND SOURCES SandboxMacOS.cpp)
else()
    list(APPEND SOURCES SandboxUnimplemented.cpp)
endif()

set(generated_bundle "${CMAKE_CURRENT_BINARY_DIR}/LessBundle.cpp")
embed_as_string(UserCSSCompilerLessBundle "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/less.min.js" "${generated_bundle}" less_bundle NAMESPACE UserCSSCompiler)
set(generated_stylus_bundle "${CMAKE_CURRENT_BINARY_DIR}/StylusBundle.cpp")
embed_as_string(UserCSSCompilerStylusBundle "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/stylus-lang-bundle.min.js" "${generated_stylus_bundle}" stylus_bundle NAMESPACE UserCSSCompiler)
list(APPEND SOURCES "${generated_bundle}" "${generated_stylus_bundle}")

add_library(usercsscompilerservice STATIC ${SOURCES})
target_include_directories(usercsscompilerservice PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/../.." "${LADYBIRD_SOURCE_DIR}/Services")
ladybird_generated_sources(usercsscompilerservice)
target_link_libraries(usercsscompilerservice PRIVATE LibCore LibCrypto LibIPC LibJSStandalone LibSandbox LibUserCSSCompilerClient)

add_executable(UserCSSCompiler main.cpp)
target_include_directories(UserCSSCompiler PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/../.." "${LADYBIRD_SOURCE_DIR}/Services")
target_link_libraries(UserCSSCompiler PRIVATE usercsscompilerservice LibCore LibCrypto LibIPC LibJSStandalone LibMain LibSandbox LibUserCSSCompilerClient)
if (WIN32)
    ladybird_windows_bin(UserCSSCompiler CONSOLE)
endif()
set_target_properties(UserCSSCompiler PROPERTIES OUTPUT_NAME ladybird-usercss)
ladybird_sign_helper_process(UserCSSCompiler)

install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/LICENSE.less-apache-2.0.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/NOTICE.less.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/LICENSE.stylus-mit.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/LICENSE.stylus-dependencies-mit.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/NOTICE.stylus.txt"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ladybird"
    COMPONENT ladybird_Runtime
)

if (BUILD_TESTING AND LINUX)
    ladybird_test("${LADYBIRD_SOURCE_DIR}/Services/UserCSSCompiler/TestUserCSSCompiler.cpp" LibWebView LIBS usercsscompilerservice LibWebCommon)
endif()
