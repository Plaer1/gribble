/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/SkiaBackendContext.h>
#include <LibTest/TestCase.h>

// A context whose GPU backend is gone (sk_context() is null). The submit path
// must not trap; it should invoke the completion callback and return.
class NullSkiaBackendContext final : public Gfx::SkiaBackendContext {
public:
    GrDirectContext* sk_context() const override { return nullptr; }
    Gfx::MetalContext& metal_context() override { VERIFY_NOT_REACHED(); }
    Gfx::VulkanContext const& vulkan_context() override { VERIFY_NOT_REACHED(); }
};

TEST_CASE(flush_and_submit_async_with_no_context_invokes_callback)
{
    auto context = adopt_ref(*new NullSkiaBackendContext);
    bool called = false;
    context->flush_and_submit_async([&] { called = true; });
    EXPECT(called);
}

TEST_CASE(repeated_degraded_submits_do_not_trap)
{
    auto context = adopt_ref(*new NullSkiaBackendContext);
    int call_count = 0;
    for (int i = 0; i < 50; ++i) {
        bool called = false;
        context->flush_and_submit_async([&] { called = true; });
        EXPECT(called);
        ++call_count;
    }
    EXPECT_EQ(call_count, 50);
}
