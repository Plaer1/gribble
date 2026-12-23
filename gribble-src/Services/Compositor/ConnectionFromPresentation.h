/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <Compositor/UpscalingAlgorithm.h>

#include <AK/Function.h>
#include <Compositor/CompositorPresentationClientEndpoint.h>
#include <Compositor/CompositorPresentationServerEndpoint.h>
#include <Compositor/CompositorState.h>
#include <LibIPC/ConnectionFromClient.h>

namespace Compositor {

// Carries the frames of the contexts bound to it, the release of their buffers and the input to them.
class ConnectionFromPresentation final
    : public IPC::ConnectionFromClient<CompositorPresentationClientEndpoint, CompositorPresentationServerEndpoint> {
    C_OBJECT(ConnectionFromPresentation);

public:
    virtual ~ConnectionFromPresentation() override;

    void set_on_death(Function<void()> on_death) { m_on_death = move(on_death); }

    PresentationId presentation_id() const { return m_presentation_id; }
    bool video_frame_generation() const { return m_video_frame_generation; }
    u32 upscaling_mask() const { return m_upscaling_mask; }
    UpscalingAlgorithm upscale_video() const { return m_upscale_video; }
    UpscalingAlgorithm upscale_canvas() const { return m_upscale_canvas; }

private:
    ConnectionFromPresentation(NonnullOwnPtr<IPC::Transport>, NonnullRefPtr<CompositorState>, RustFFI::FfiPresentationCapabilities const&);

    virtual void die() override;

    virtual ErrorOr<OwnPtr<IPC::MessageBuffer>> handle_raw(IPC::RawMessage&) override;
    virtual void set_upscaling_algorithms(u8 video, u8 canvas, bool interpolate) override;
    virtual void take_svg_screenshot(Web::CompositorContextId, Gfx::IntRect capture_rect, double device_pixel_ratio, bool full_page, IPC::Reply<Optional<Core::AnonymousBuffer>>) override;
    virtual void take_frame_snapshot(Web::CompositorContextId, IPC::Reply<Optional<Gfx::ShareableBitmap>>) override;

    bool is_bound_to(Web::CompositorContextId) const;
    bool m_video_frame_generation { false };
    u32 m_upscaling_mask { 1 };
    UpscalingAlgorithm m_upscale_video { UpscalingAlgorithm::Off };
    UpscalingAlgorithm m_upscale_canvas { UpscalingAlgorithm::Off };

    NonnullRefPtr<CompositorState> m_compositor_state;
    PresentationId m_presentation_id;
    Function<void()> m_on_death;
};

}
