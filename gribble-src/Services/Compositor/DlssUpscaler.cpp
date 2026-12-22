/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <Compositor/DlssUpscaler.h>

namespace Compositor {

bool DlssFeatureState::feature_matches(TemporalUpscalingFrame const& frame) const
{
    return m_handle
        && frame.document_id == m_configuration.document_id
        && frame.surface_generation == m_configuration.surface_generation
        && frame.render_width == m_configuration.render_width
        && frame.render_height == m_configuration.render_height
        && frame.output_width == m_configuration.output_width
        && frame.output_height == m_configuration.output_height
        && frame.reversed_depth == m_configuration.reversed_depth;
}

void DlssFeatureState::set_created(TemporalUpscalingFrame const& frame)
{
    m_configuration = frame;
    m_last_frame = {};
    m_last_submitted_frame_number = 0;
}

bool DlssFeatureState::reset_required(TemporalUpscalingFrame const& frame) const
{
    return !m_last_frame.frame_number || !frame.continues(m_last_frame);
}

void DlssFeatureState::record_evaluation(TemporalUpscalingFrame const& frame, DlssResult result)
{
    m_last_submitted_frame_number = frame.frame_number;
    m_last_frame = result ? frame : TemporalUpscalingFrame {};
}

}
