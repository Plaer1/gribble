/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>

namespace Compositor {

// Values shared by the trusted browser presentation and the compositor.
enum class UpscalingAlgorithm : u8 {
    Off = 0,
    Fsr1Easu = 1,
    Fsr1EasuRcas = 2,
    Nis = 3,
    Fsr2 = 4,
    Xess = 5,
    Dlss = 6,
    RtxVideo = 7,
    MetalFxSpatial = 8,
};

}
