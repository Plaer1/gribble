/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "TemporalUpscaling.h"
#include <memory>

struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

namespace Compositor {

struct XeSSInputRange {
    uint32_t optimal_width;
    uint32_t optimal_height;
    uint32_t minimum_width;
    uint32_t minimum_height;
    uint32_t maximum_width;
    uint32_t maximum_height;
};

struct XeSSStatus {
    enum Code {
        Success,
        InvalidPath,
        RuntimeUnavailable,
        MissingExport,
        IncompatibleRuntime,
        InvalidFrame,
        SdkFailure,
    } code;
    int32_t sdk_result { 0 };
};

class XeSSUpscaler final {
public:
    // The application supplies a fully qualified path in its trusted SDK
    // directory. This call can block and must finish before recording frames.
    static std::unique_ptr<XeSSUpscaler> create(ID3D12Device&, wchar_t const* runtime_path, TemporalUpscalingFrame const&, XeSSStatus&);
    ~XeSSUpscaler();

    XeSSInputRange input_range() const;
    bool recommends_driver_update() const;

    // Each context belongs to one surface and is used by a single recording thread.
    // The caller provides a dedicated direct list, transitions color, depth and
    // motion to NON_PIXEL_SHADER_RESOURCE and output to UNORDERED_ACCESS, and
    // restores the needed states before sampling. Failed lists must be discarded.
    // Keep resources, this context and the DLL alive until the queue fence passes.
    // Inputs are linear opaque SDR, with unit pre-exposure.
    XeSSStatus record(ID3D12GraphicsCommandList&, TemporalUpscalingFrame const&, ID3D12Resource& color, ID3D12Resource& depth, ID3D12Resource& motion, ID3D12Resource& output);
    void reset_history();

private:
    struct Impl;
    explicit XeSSUpscaler(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> m_impl;
};

}
