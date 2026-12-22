set(SOURCES
    AnimatedImage.cpp
    BackingStoreFactory.cpp
    BitmapExport.cpp
    Canvas2DCommandPlayer.cpp
    CanvasHost.cpp
    ColorSpaceSkia.cpp
    CompositorState.cpp
    ContextRasterTargets.cpp
    DisplayListPlayerSkia.cpp
    DisplayListPlayerSVG.cpp
    DisplayListRasterCache.cpp
    DrawnResources.cpp
    FontSkia.cpp
    GainMapSkia.cpp
    ConnectionFromClient.cpp
    ConnectionFromPresentation.cpp
    ConnectionFromWebContent.cpp
    OpenGLContext.cpp
    PaintingSurface.cpp
    PresentableSurface.cpp
    RenderClockConnection.cpp
    SkiaBackendContext.cpp
    SkiaUtils.cpp
    VideoFrameHolds.cpp
    VideoFrameSkia.cpp
    VSyncScheduler.cpp
)

set(GENERATED_SOURCES
    CompositorControlClientEndpoint.h
    CompositorControlServerEndpoint.h
    CompositorPresentationClientEndpoint.h
    CompositorPresentationServerEndpoint.h
    CompositorWebContentClientEndpoint.h
    CompositorWebContentServerEndpoint.h
    RenderClockClientEndpoint.h
    RenderClockServerEndpoint.h
)

import_rust_crate(MANIFEST_PATH Rust/Cargo.toml CRATE_NAME compositor_core FEATURES allocator FFI_HEADER CompositorCoreRustFFI.h)
target_link_libraries(compositor_core INTERFACE LibGfx)
# The copy of libgfx_rust in the archive calls HarfBuzz, which it leaves to its users to link.
target_link_libraries(compositor_core INTERFACE $<LINK_ONLY:harfbuzz>)
test_rust_crate(MANIFEST_PATH Rust/Cargo.toml CRATE_NAME compositor_core)

add_library(compositorservice STATIC ${SOURCES} ${GENERATED_SOURCES})
ladybird_generated_sources(compositorservice)

if(NOT IOS)
    add_executable(Compositor main.cpp)

    if (LINUX OR ANDROID)
        target_sources(Compositor PRIVATE SandboxLinux.cpp)
    elseif (APPLE)
        target_sources(Compositor PRIVATE SandboxMacOS.cpp)
    endif()
endif()

target_include_directories(compositorservice PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/../..)
target_include_directories(compositorservice PRIVATE ${LADYBIRD_SOURCE_DIR}/Services/)

# iOS skia is built with the CoreText font manager only (no
# SkFontMgr_New_Custom_Empty in the archive). FontSkia.cpp already has the
# RefEmpty path behind SK_FONTMGR_CORETEXT_AVAILABLE — select it here.
if(IOS)
    target_compile_definitions(compositorservice PRIVATE SK_FONTMGR_CORETEXT_AVAILABLE=1)
endif()

if(NOT IOS)
    if (ANDROID)
        # The Rust core includes libcompositing_rust. Resolve it before the standalone archive.
        target_link_libraries(Compositor PRIVATE compositor_core)
    endif()
    target_link_libraries(Compositor PRIVATE compositorservice LibCore LibGfx LibMain LibPlatformFeatures LibSandbox)
endif()
# ANGLE must precede Skia so macOS GLES symbols bind to ANGLE rather than the
# OpenGL framework pulled in by Skia.
target_link_libraries(compositorservice PRIVATE LibCore LibGfx LibImageDecoderClient LibIPC LibMedia LibCompositing compositor_core ${ANGLE_TARGETS} skia)

if ((LINUX OR BSD) AND NOT BUILD_SHARED_LIBS)
    target_link_options(compositorservice INTERFACE LINKER:--allow-multiple-definition)
endif()

if (HAS_FONTCONFIG)
    target_link_libraries(compositorservice PRIVATE Fontconfig::Fontconfig)
    target_link_libraries(Compositor PRIVATE Fontconfig::Fontconfig)
endif()

if (HAS_DIRECTX AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64|amd64)$")
    set(GRIBBLE_FIDELITYFX_ROOT "" CACHE PATH "AMD SDK Kits/FidelityFX directory")
    set(GRIBBLE_XESS_ROOT "" CACHE PATH "Intel XeSS SDK directory containing inc/")
    if (GRIBBLE_FIDELITYFX_ROOT)
        target_sources(compositorservice PRIVATE FidelityFx.cpp)
        target_include_directories(compositorservice SYSTEM PRIVATE "${GRIBBLE_FIDELITYFX_ROOT}")
    endif()
    if (GRIBBLE_XESS_ROOT)
        target_sources(compositorservice PRIVATE XeFrameGeneration.cpp)
        target_include_directories(compositorservice SYSTEM PRIVATE "${GRIBBLE_XESS_ROOT}/inc")
        target_link_libraries(compositorservice PRIVATE user32)
    endif()
endif()

if (HAS_DIRECTX)
    target_sources(compositorservice PRIVATE Direct3DCompletionFence.cpp)
endif()

if (HAS_VULKAN)
    target_sources(compositorservice PRIVATE SkiaVulkanMemoryAllocator.cpp)
    target_link_libraries(compositorservice PRIVATE Vulkan::Vulkan GPUOpen::VulkanMemoryAllocator)
endif()

if (USE_VULKAN_DMABUF_IMAGES)
    target_sources(compositorservice PRIVATE VideoFrameSkiaVulkan.cpp)
endif()

if (HAS_DIRECTX)
    target_sources(compositorservice PRIVATE VideoFrameSkiaDirect3D.cpp RtxVideoUpscaler.cpp RtxVideoUpscalerDirect3D.cpp)
    target_link_libraries(compositorservice PRIVATE d3d11)
endif()

if (APPLE AND NOT IOS)
    target_sources(compositorservice PRIVATE MainDispatchQueue.mm VideoFrameSkia.mm MetalFx.mm)
    target_link_libraries(compositorservice PRIVATE "-weak_framework MetalFX" "-framework Metal")
    target_link_libraries(compositorservice PUBLIC "-framework AVFoundation" "-framework CoreGraphics" "-framework CoreMedia" "-framework CoreVideo" "-framework IOSurface" "-framework QuartzCore")
endif()

if (WIN32)
    target_link_libraries(compositorservice PRIVATE LibThreading dxgi)
    ladybird_windows_bin(Compositor CONSOLE)
endif()

if(NOT IOS)
    set_target_properties(Compositor PROPERTIES OUTPUT_NAME ladybird-gpu)
    ladybird_sign_helper_process(Compositor)
endif()
