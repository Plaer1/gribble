/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/ConnectionFromPresentation.h>
#ifdef AK_OS_MACOS
#    include <Compositor/MetalFx.h>
#endif
#include <Compositor/SkiaBackendContext.h>
#include <gpu/ganesh/GrDirectContext.h>

#if defined(AK_OS_WINDOWS) && defined(USE_DIRECTX)
#    include <Compositor/RtxVideoUpscaler.h>
#    include <dxgi.h>
#endif
#include <LibIPC/Transport.h>

namespace Compositor {

ConnectionFromPresentation::ConnectionFromPresentation(NonnullOwnPtr<IPC::Transport> transport, NonnullRefPtr<CompositorState> compositor_state, RustFFI::FfiPresentationCapabilities const& capabilities)
    : IPC::ConnectionFromClient<CompositorPresentationClientEndpoint, CompositorPresentationServerEndpoint>(*this, move(transport), 1)
    , m_compositor_state(move(compositor_state))
{
    m_presentation_id = m_compositor_state->register_presentation(*this, capabilities);

    // Snapshot the existing device once per connection. Never create devices,
    // load vendor libraries or submit work when a settings menu opens.
    auto context = m_compositor_state->skia_backend_context();
    if (!context || !context->sk_context() || context->sk_context()->abandoned())
        return;
    auto enable = [&](UpscalingAlgorithm mode) { m_upscaling_mask |= 1u << static_cast<u8>(mode); };
    enable(UpscalingAlgorithm::Fsr1Easu);
    enable(UpscalingAlgorithm::Fsr1EasuRcas);
    enable(UpscalingAlgorithm::Nis);
#ifdef AK_OS_MACOS
    if (metal_fx_capabilities(*context).spatial)
        enable(UpscalingAlgorithm::MetalFxSpatial);
#endif
#if defined(AK_OS_WINDOWS) && defined(USE_DIRECTX)
    if (context->sk_context()->backend() == GrBackendApi::kDirect3D) {
        DXGI_ADAPTER_DESC1 desc {};
        auto* adapter = context->direct3d_context().adapter();
        if (adapter && SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            enable(UpscalingAlgorithm::RtxVideo);
    }
#endif
}

ConnectionFromPresentation::~ConnectionFromPresentation()
{
    m_compositor_state->unregister_presentation(*this);
}

void ConnectionFromPresentation::die()
{
    auto protector = NonnullRefPtr { *this };
    m_compositor_state->unregister_presentation(*this);
    if (auto on_death = move(m_on_death))
        on_death();
}

bool ConnectionFromPresentation::is_bound_to(Web::CompositorContextId context_id) const
{
    return m_compositor_state->presentation_for_context(context_id) == this;
}

ErrorOr<OwnPtr<IPC::MessageBuffer>> ConnectionFromPresentation::handle_raw(IPC::RawMessage& message)
{
    auto outcome = m_compositor_state->handle_message_from_presentation(m_presentation_id, message);
    if (outcome.misbehavior.has_value())
        did_misbehave(outcome.misbehavior->characters());
    return nullptr;
}

void ConnectionFromPresentation::set_upscaling_algorithms(u8 requested_video, u8 requested_canvas, bool interpolate)
{
    constexpr auto last = static_cast<u8>(UpscalingAlgorithm::MetalFxSpatial);
    if (requested_video > last || requested_canvas > last) {
        did_misbehave("Invalid upscaling algorithm");
        return;
    }
    if (!(m_upscaling_mask & (1u << requested_video)))
        requested_video = 0;
    if (!(m_upscaling_mask & (1u << requested_canvas)) || requested_canvas == static_cast<u8>(UpscalingAlgorithm::RtxVideo))
        requested_canvas = 0;
    auto video = static_cast<UpscalingAlgorithm>(requested_video);
    auto canvas = static_cast<UpscalingAlgorithm>(requested_canvas);
    if (m_upscale_video == video && m_upscale_canvas == canvas && m_video_frame_generation == interpolate)
        return;
#if defined(AK_OS_WINDOWS) && defined(USE_DIRECTX)
    if (m_upscale_video == UpscalingAlgorithm::RtxVideo && video != UpscalingAlgorithm::RtxVideo)
        clear_rtx_video_upscaler();
#endif
    m_video_frame_generation = interpolate;
    m_upscale_video = video;
    m_upscale_canvas = canvas;
    m_compositor_state->repaint_presentation(m_presentation_id);
}

void ConnectionFromPresentation::take_frame_snapshot(Web::CompositorContextId context_id, u64 request_id)
{
    Optional<Gfx::ShareableBitmap> snapshot;
    if (is_bound_to(context_id))
        snapshot = m_compositor_state->take_frame_snapshot(context_id);
    async_did_take_frame_snapshot(request_id, move(snapshot));
}

void ConnectionFromPresentation::take_svg_screenshot(Web::CompositorContextId context_id, u64 request_id, Gfx::IntRect capture_rect, double device_pixel_ratio, bool full_page)
{
    if (!is_bound_to(context_id)) {
        async_did_take_svg_screenshot(request_id, {});
        return;
    }
    m_compositor_state->request_svg_screenshot(m_presentation_id, context_id, request_id, capture_rect, device_pixel_ratio, full_page);
}


}
