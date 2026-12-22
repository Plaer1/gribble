/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <Compositor/DlssUpscaler.h>
#include <nvsdk_ngx_helpers.h>

namespace Compositor {

inline DlssResult dlss_result(NVSDK_NGX_Result result, DlssStatus failure = DlssStatus::VendorError)
{
    return { NVSDK_NGX_SUCCEED(result) ? DlssStatus::Success : failure, static_cast<uint32_t>(result) };
}

inline bool valid_dlss_config(DlssRuntimeConfig const& config)
{
    return config.project_id && *config.project_id
        && config.data_directory && *config.data_directory
        && config.runtime_directory && *config.runtime_directory;
}

inline NVSDK_NGX_FeatureCommonInfo dlss_common_info(DlssRuntimeConfig const& config)
{
    NVSDK_NGX_FeatureCommonInfo result {};
    result.PathListInfo = { &config.runtime_directory, 1 };
    result.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;
    result.LoggingInfo.DisableOtherLoggingSinks = true;
    return result;
}

inline NVSDK_NGX_FeatureDiscoveryInfo dlss_discovery_info(DlssRuntimeConfig const& config, NVSDK_NGX_FeatureCommonInfo const& common)
{
    NVSDK_NGX_FeatureDiscoveryInfo info {};
    info.SDKVersion = NVSDK_NGX_Version_API;
    info.FeatureID = NVSDK_NGX_Feature_SuperSampling;
    info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
    info.Identifier.v.ProjectDesc = { config.project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "Gribble" };
    info.ApplicationDataPath = config.data_directory;
    info.FeatureInfo = &common;
    return info;
}

inline DlssResult dlss_check_capabilities(NVSDK_NGX_Parameter* parameters)
{
    int needs_update = 0;
    if (NVSDK_NGX_SUCCEED(NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_update)) && needs_update)
        return { DlssStatus::DriverUpdateRequired };

    int available = 0;
    auto result = NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    if (NVSDK_NGX_FAILED(result))
        return dlss_result(result, DlssStatus::RuntimeUnavailable);
    return { available ? DlssStatus::Success : DlssStatus::RuntimeUnavailable };
}

inline NVSDK_NGX_PerfQuality_Value ngx_quality(DlssQuality quality)
{
    switch (quality) {
    case DlssQuality::Balanced:
        return NVSDK_NGX_PerfQuality_Value_Balanced;
    case DlssQuality::Quality:
        return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    default:
        return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    }
}

inline DlssResult dlss_query_sizes(NVSDK_NGX_Parameter* capabilities, uint32_t width, uint32_t height, DlssQuality quality, DlssRenderSizes& sizes)
{
    if (!width || !height || uint64_t { width } * height > 8'294'400)
        return { DlssStatus::InvalidInput };

    sizes = {};
    float unused_sharpness = 0;
    auto result = NGX_DLSS_GET_OPTIMAL_SETTINGS(capabilities, width, height, ngx_quality(quality),
        &sizes.optimal_width, &sizes.optimal_height, &sizes.max_width, &sizes.max_height,
        &sizes.min_width, &sizes.min_height, &unused_sharpness);
    if (NVSDK_NGX_FAILED(result))
        return dlss_result(result, DlssStatus::UnsupportedRenderSize);
    if (!sizes.optimal_width || !sizes.optimal_height || sizes.min_width > sizes.max_width || sizes.min_height > sizes.max_height)
        return { DlssStatus::UnsupportedRenderSize };
    return { DlssStatus::Success };
}

inline bool dlss_can_render(TemporalUpscalingFrame const& frame, DlssRenderSizes const& sizes)
{
    return frame.render_width >= sizes.min_width && frame.render_height >= sizes.min_height
        && frame.render_width <= sizes.max_width && frame.render_height <= sizes.max_height;
}

inline NVSDK_NGX_DLSS_Create_Params dlss_create_params(TemporalUpscalingFrame const& frame, DlssQuality quality)
{
    NVSDK_NGX_DLSS_Create_Params create {};
    create.Feature.InWidth = frame.render_width;
    create.Feature.InHeight = frame.render_height;
    create.Feature.InTargetWidth = frame.output_width;
    create.Feature.InTargetHeight = frame.output_height;
    create.Feature.InPerfQualityValue = ngx_quality(quality);
    // Cooperative submission uses SDR color and non-jittered, render-resolution motion vectors.
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    if (frame.reversed_depth)
        create.InFeatureCreateFlags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    return create;
}

template<typename Evaluation>
void fill_dlss_evaluation(Evaluation& evaluate, TemporalUpscalingFrame const& frame, bool reset)
{
    evaluate.InRenderSubrectDimensions = { frame.render_width, frame.render_height };
    evaluate.InJitterOffsetX = frame.jitter_x;
    evaluate.InJitterOffsetY = frame.jitter_y;
    evaluate.InMVScaleX = frame.motion_vector_scale_x;
    evaluate.InMVScaleY = frame.motion_vector_scale_y;
    evaluate.InPreExposure = frame.pre_exposure;
    evaluate.InExposureScale = 1;
    evaluate.InFrameTimeDeltaInMsec = frame.delta_ms;
    evaluate.InReset = reset;
}

}
