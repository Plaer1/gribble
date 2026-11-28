set(SOURCES
    Client.cpp
)

if (NOT SERENITYOS)
    compile_ipc(../../Services/UserCSSCompiler/UserCSSCompilerClient.ipc ../../Services/UserCSSCompiler/UserCSSCompilerClientEndpoint.h)
    compile_ipc(../../Services/UserCSSCompiler/UserCSSCompilerServer.ipc ../../Services/UserCSSCompiler/UserCSSCompilerServerEndpoint.h)
endif()

set(GENERATED_SOURCES
    ../../Services/UserCSSCompiler/UserCSSCompilerClientEndpoint.h
    ../../Services/UserCSSCompiler/UserCSSCompilerServerEndpoint.h
)

ladybird_lib(LibUserCSSCompilerClient usercsscompilerclient)
ladybird_generated_sources(LibUserCSSCompilerClient)
target_link_libraries(LibUserCSSCompilerClient PRIVATE LibCore LibIPC)
