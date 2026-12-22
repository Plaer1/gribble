// The MIT License(MIT)
//
// Copyright (c) 2022 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of
// this software and associated documentation files(the "Software"), to deal in
// the Software without restriction, including without limitation the rights to
// use, copy, modify, merge, publish, distribute, sublicense, and / or sell copies of
// the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
// FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
// IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
// CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.


// NVScaler and its coefficient tables, pinned to NVIDIA Image Scaling
// 35e13ba316c98eeecf16f37eae70ce88019911f6 (NIS/NIS_Scaler.h and NIS/NIS_Config.h).
// SPDX-License-Identifier: MIT

#pragma once

namespace Compositor {

inline constexpr float nis_coef_scale[384] = {
    0.0f, 0.0f, 1.0000f, 0.0f, 0.0f, 0.0f,
    0.0029f, -0.0127f, 1.0000f, 0.0132f, -0.0034f, 0.0f,
    0.0063f, -0.0249f, 0.9985f, 0.0269f, -0.0068f, 0.0f,
    0.0088f, -0.0361f, 0.9956f, 0.0415f, -0.0103f, 0.0005f,
    0.0117f, -0.0474f, 0.9932f, 0.0562f, -0.0142f, 0.0005f,
    0.0142f, -0.0576f, 0.9897f, 0.0713f, -0.0181f, 0.0005f,
    0.0166f, -0.0674f, 0.9844f, 0.0874f, -0.0220f, 0.0010f,
    0.0186f, -0.0762f, 0.9785f, 0.1040f, -0.0264f, 0.0015f,
    0.0205f, -0.0850f, 0.9727f, 0.1206f, -0.0308f, 0.0020f,
    0.0225f, -0.0928f, 0.9648f, 0.1382f, -0.0352f, 0.0024f,
    0.0239f, -0.1006f, 0.9575f, 0.1558f, -0.0396f, 0.0029f,
    0.0254f, -0.1074f, 0.9487f, 0.1738f, -0.0439f, 0.0034f,
    0.0264f, -0.1138f, 0.9390f, 0.1929f, -0.0488f, 0.0044f,
    0.0278f, -0.1191f, 0.9282f, 0.2119f, -0.0537f, 0.0049f,
    0.0288f, -0.1245f, 0.9170f, 0.2310f, -0.0581f, 0.0059f,
    0.0293f, -0.1294f, 0.9058f, 0.2510f, -0.0630f, 0.0063f,
    0.0303f, -0.1333f, 0.8926f, 0.2710f, -0.0679f, 0.0073f,
    0.0308f, -0.1367f, 0.8789f, 0.2915f, -0.0728f, 0.0083f,
    0.0308f, -0.1401f, 0.8657f, 0.3120f, -0.0776f, 0.0093f,
    0.0313f, -0.1426f, 0.8506f, 0.3330f, -0.0825f, 0.0103f,
    0.0313f, -0.1445f, 0.8354f, 0.3540f, -0.0874f, 0.0112f,
    0.0313f, -0.1460f, 0.8193f, 0.3755f, -0.0923f, 0.0122f,
    0.0313f, -0.1470f, 0.8022f, 0.3965f, -0.0967f, 0.0137f,
    0.0308f, -0.1479f, 0.7856f, 0.4185f, -0.1016f, 0.0146f,
    0.0303f, -0.1479f, 0.7681f, 0.4399f, -0.1060f, 0.0156f,
    0.0298f, -0.1479f, 0.7505f, 0.4614f, -0.1104f, 0.0166f,
    0.0293f, -0.1470f, 0.7314f, 0.4829f, -0.1147f, 0.0181f,
    0.0288f, -0.1460f, 0.7119f, 0.5049f, -0.1187f, 0.0190f,
    0.0278f, -0.1445f, 0.6929f, 0.5264f, -0.1226f, 0.0200f,
    0.0273f, -0.1431f, 0.6724f, 0.5479f, -0.1260f, 0.0215f,
    0.0264f, -0.1411f, 0.6528f, 0.5693f, -0.1299f, 0.0225f,
    0.0254f, -0.1387f, 0.6323f, 0.5903f, -0.1328f, 0.0234f,
    0.0244f, -0.1357f, 0.6113f, 0.6113f, -0.1357f, 0.0244f,
    0.0234f, -0.1328f, 0.5903f, 0.6323f, -0.1387f, 0.0254f,
    0.0225f, -0.1299f, 0.5693f, 0.6528f, -0.1411f, 0.0264f,
    0.0215f, -0.1260f, 0.5479f, 0.6724f, -0.1431f, 0.0273f,
    0.0200f, -0.1226f, 0.5264f, 0.6929f, -0.1445f, 0.0278f,
    0.0190f, -0.1187f, 0.5049f, 0.7119f, -0.1460f, 0.0288f,
    0.0181f, -0.1147f, 0.4829f, 0.7314f, -0.1470f, 0.0293f,
    0.0166f, -0.1104f, 0.4614f, 0.7505f, -0.1479f, 0.0298f,
    0.0156f, -0.1060f, 0.4399f, 0.7681f, -0.1479f, 0.0303f,
    0.0146f, -0.1016f, 0.4185f, 0.7856f, -0.1479f, 0.0308f,
    0.0137f, -0.0967f, 0.3965f, 0.8022f, -0.1470f, 0.0313f,
    0.0122f, -0.0923f, 0.3755f, 0.8193f, -0.1460f, 0.0313f,
    0.0112f, -0.0874f, 0.3540f, 0.8354f, -0.1445f, 0.0313f,
    0.0103f, -0.0825f, 0.3330f, 0.8506f, -0.1426f, 0.0313f,
    0.0093f, -0.0776f, 0.3120f, 0.8657f, -0.1401f, 0.0308f,
    0.0083f, -0.0728f, 0.2915f, 0.8789f, -0.1367f, 0.0308f,
    0.0073f, -0.0679f, 0.2710f, 0.8926f, -0.1333f, 0.0303f,
    0.0063f, -0.0630f, 0.2510f, 0.9058f, -0.1294f, 0.0293f,
    0.0059f, -0.0581f, 0.2310f, 0.9170f, -0.1245f, 0.0288f,
    0.0049f, -0.0537f, 0.2119f, 0.9282f, -0.1191f, 0.0278f,
    0.0044f, -0.0488f, 0.1929f, 0.9390f, -0.1138f, 0.0264f,
    0.0034f, -0.0439f, 0.1738f, 0.9487f, -0.1074f, 0.0254f,
    0.0029f, -0.0396f, 0.1558f, 0.9575f, -0.1006f, 0.0239f,
    0.0024f, -0.0352f, 0.1382f, 0.9648f, -0.0928f, 0.0225f,
    0.0020f, -0.0308f, 0.1206f, 0.9727f, -0.0850f, 0.0205f,
    0.0015f, -0.0264f, 0.1040f, 0.9785f, -0.0762f, 0.0186f,
    0.0010f, -0.0220f, 0.0874f, 0.9844f, -0.0674f, 0.0166f,
    0.0005f, -0.0181f, 0.0713f, 0.9897f, -0.0576f, 0.0142f,
    0.0005f, -0.0142f, 0.0562f, 0.9932f, -0.0474f, 0.0117f,
    0.0005f, -0.0103f, 0.0415f, 0.9956f, -0.0361f, 0.0088f,
    0.0f, -0.0068f, 0.0269f, 0.9985f, -0.0249f, 0.0063f,
    0.0f, -0.0034f, 0.0132f, 1.0000f, -0.0127f, 0.0029f,
};

inline constexpr float nis_coef_usm[384] = {
    0.0f, -0.6001f, 1.2002f, -0.6001f, 0.0f, 0.0f,
    0.0029f, -0.6084f, 1.1987f, -0.5903f, -0.0029f, 0.0f,
    0.0049f, -0.6147f, 1.1958f, -0.5791f, -0.0068f, 0.0005f,
    0.0073f, -0.6196f, 1.1890f, -0.5659f, -0.0103f, 0.0f,
    0.0093f, -0.6235f, 1.1802f, -0.5513f, -0.0151f, 0.0f,
    0.0112f, -0.6265f, 1.1699f, -0.5352f, -0.0195f, 0.0005f,
    0.0122f, -0.6270f, 1.1582f, -0.5181f, -0.0259f, 0.0005f,
    0.0142f, -0.6284f, 1.1455f, -0.5005f, -0.0317f, 0.0005f,
    0.0156f, -0.6265f, 1.1274f, -0.4790f, -0.0386f, 0.0005f,
    0.0166f, -0.6235f, 1.1089f, -0.4570f, -0.0454f, 0.0010f,
    0.0176f, -0.6187f, 1.0879f, -0.4346f, -0.0532f, 0.0010f,
    0.0181f, -0.6138f, 1.0659f, -0.4102f, -0.0615f, 0.0015f,
    0.0190f, -0.6069f, 1.0405f, -0.3843f, -0.0698f, 0.0015f,
    0.0195f, -0.6006f, 1.0161f, -0.3574f, -0.0796f, 0.0020f,
    0.0200f, -0.5928f, 0.9893f, -0.3286f, -0.0898f, 0.0024f,
    0.0200f, -0.5820f, 0.9580f, -0.2988f, -0.1001f, 0.0029f,
    0.0200f, -0.5728f, 0.9292f, -0.2690f, -0.1104f, 0.0034f,
    0.0200f, -0.5620f, 0.8975f, -0.2368f, -0.1226f, 0.0039f,
    0.0205f, -0.5498f, 0.8643f, -0.2046f, -0.1343f, 0.0044f,
    0.0200f, -0.5371f, 0.8301f, -0.1709f, -0.1465f, 0.0049f,
    0.0195f, -0.5239f, 0.7944f, -0.1367f, -0.1587f, 0.0054f,
    0.0195f, -0.5107f, 0.7598f, -0.1021f, -0.1724f, 0.0059f,
    0.0190f, -0.4966f, 0.7231f, -0.0649f, -0.1865f, 0.0063f,
    0.0186f, -0.4819f, 0.6846f, -0.0288f, -0.1997f, 0.0068f,
    0.0186f, -0.4668f, 0.6460f, 0.0093f, -0.2144f, 0.0073f,
    0.0176f, -0.4507f, 0.6055f, 0.0479f, -0.2290f, 0.0083f,
    0.0171f, -0.4370f, 0.5693f, 0.0859f, -0.2446f, 0.0088f,
    0.0161f, -0.4199f, 0.5283f, 0.1255f, -0.2598f, 0.0098f,
    0.0161f, -0.4048f, 0.4883f, 0.1655f, -0.2754f, 0.0103f,
    0.0151f, -0.3887f, 0.4497f, 0.2041f, -0.2910f, 0.0107f,
    0.0142f, -0.3711f, 0.4072f, 0.2446f, -0.3066f, 0.0117f,
    0.0137f, -0.3555f, 0.3672f, 0.2852f, -0.3228f, 0.0122f,
    0.0132f, -0.3394f, 0.3262f, 0.3262f, -0.3394f, 0.0132f,
    0.0122f, -0.3228f, 0.2852f, 0.3672f, -0.3555f, 0.0137f,
    0.0117f, -0.3066f, 0.2446f, 0.4072f, -0.3711f, 0.0142f,
    0.0107f, -0.2910f, 0.2041f, 0.4497f, -0.3887f, 0.0151f,
    0.0103f, -0.2754f, 0.1655f, 0.4883f, -0.4048f, 0.0161f,
    0.0098f, -0.2598f, 0.1255f, 0.5283f, -0.4199f, 0.0161f,
    0.0088f, -0.2446f, 0.0859f, 0.5693f, -0.4370f, 0.0171f,
    0.0083f, -0.2290f, 0.0479f, 0.6055f, -0.4507f, 0.0176f,
    0.0073f, -0.2144f, 0.0093f, 0.6460f, -0.4668f, 0.0186f,
    0.0068f, -0.1997f, -0.0288f, 0.6846f, -0.4819f, 0.0186f,
    0.0063f, -0.1865f, -0.0649f, 0.7231f, -0.4966f, 0.0190f,
    0.0059f, -0.1724f, -0.1021f, 0.7598f, -0.5107f, 0.0195f,
    0.0054f, -0.1587f, -0.1367f, 0.7944f, -0.5239f, 0.0195f,
    0.0049f, -0.1465f, -0.1709f, 0.8301f, -0.5371f, 0.0200f,
    0.0044f, -0.1343f, -0.2046f, 0.8643f, -0.5498f, 0.0205f,
    0.0039f, -0.1226f, -0.2368f, 0.8975f, -0.5620f, 0.0200f,
    0.0034f, -0.1104f, -0.2690f, 0.9292f, -0.5728f, 0.0200f,
    0.0029f, -0.1001f, -0.2988f, 0.9580f, -0.5820f, 0.0200f,
    0.0024f, -0.0898f, -0.3286f, 0.9893f, -0.5928f, 0.0200f,
    0.0020f, -0.0796f, -0.3574f, 1.0161f, -0.6006f, 0.0195f,
    0.0015f, -0.0698f, -0.3843f, 1.0405f, -0.6069f, 0.0190f,
    0.0015f, -0.0615f, -0.4102f, 1.0659f, -0.6138f, 0.0181f,
    0.0010f, -0.0532f, -0.4346f, 1.0879f, -0.6187f, 0.0176f,
    0.0010f, -0.0454f, -0.4570f, 1.1089f, -0.6235f, 0.0166f,
    0.0005f, -0.0386f, -0.4790f, 1.1274f, -0.6265f, 0.0156f,
    0.0005f, -0.0317f, -0.5005f, 1.1455f, -0.6284f, 0.0142f,
    0.0005f, -0.0259f, -0.5181f, 1.1582f, -0.6270f, 0.0122f,
    0.0005f, -0.0195f, -0.5352f, 1.1699f, -0.6265f, 0.0112f,
    0.0f, -0.0151f, -0.5513f, 1.1802f, -0.6235f, 0.0093f,
    0.0f, -0.0103f, -0.5659f, 1.1890f, -0.6196f, 0.0073f,
    0.0005f, -0.0068f, -0.5791f, 1.1958f, -0.6147f, 0.0049f,
    0.0f, -0.0029f, -0.5903f, 1.1987f, -0.6084f, 0.0029f,
};

inline constexpr auto nis_sksl = R"(
uniform shader source;
uniform shader linear_source;
uniform float2 destination_origin;
uniform float2 destination_to_source;
uniform float2 source_size;
uniform shader coefficient_table;

float2 coefficients(int phase, int tap)
{
    float4 bytes = floor(float4(coefficient_table.eval(float2(float(tap) + 0.5, float(phase) + 0.5))) * 255.0 + 0.5);
    return (bytes.rb * 256.0 + bytes.ga) * (4.0 / 65535.0) - 2.0;
}

// SDR configuration with the NVIDIA SDK default sharpness of 0.5.
const float kDetectRatio = 2.0 * 1127.0 / 1024.0;
const float kDetectThres = 64.0 / 1024.0;
const float kMinContrastRatio = 2.0;
const float kRatioNorm = 1.0 / 8.0;
const float kContrastBoost = 1.0;
const float kEps = 1.0 / 255.0;
const float kSharpStartY = 0.45;
const float kSharpScaleY = 1.0 / 0.45;
const float kSharpStrengthMin = 0.4;
const float kSharpStrengthScale = 1.2;
const float kSharpLimitMin = 0.14;
const float kSharpLimitScale = 0.36;

float luminance(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float4 GetEdgeMap(float a, float b, float c, float d, float e, float f, float g, float h, float i)
{
    float g_0 = abs(a + b + c - g - h - i);
    float g_45 = abs(d + a + b - h - i - f);
    float g_90 = abs(a + d + g - c - f - i);
    float g_135 = abs(d + g + h - b - c - f);
    float g_0_90_max = max(g_0, g_90);
    float g_0_90_min = min(g_0, g_90);
    float g_45_135_max = max(g_45, g_135);
    float g_45_135_min = min(g_45, g_135);
    float e_0_90 = 0;
    float e_45_135 = 0;
    if (g_0_90_max + g_45_135_max == 0)
    {
        return float4(0, 0, 0, 0);
    }
    e_0_90 = min(g_0_90_max / (g_0_90_max + g_45_135_max), 1.0);
    e_45_135 = 1.0 - e_0_90;
    bool c_0_90 = (g_0_90_max > (g_0_90_min * kDetectRatio)) && (g_0_90_max > kDetectThres) && (g_0_90_max > g_45_135_min);
    bool c_45_135 = (g_45_135_max > (g_45_135_min * kDetectRatio)) && (g_45_135_max > kDetectThres) && (g_45_135_max > g_0_90_min);
    bool c_g_0_90 = g_0_90_max == g_0;
    bool c_g_45_135 = g_45_135_max == g_45;
    float f_e_0_90 = (c_0_90 && c_45_135) ? e_0_90 : 1.0;
    float f_e_45_135 = (c_0_90 && c_45_135) ? e_45_135 : 1.0;
    float weight_0 = (c_0_90 && c_g_0_90) ? f_e_0_90 : 0.0;
    float weight_90 = (c_0_90 && !c_g_0_90) ? f_e_0_90 : 0.0;
    float weight_45 = (c_45_135 && c_g_45_135) ? f_e_45_135 : 0.0;
    float weight_135 = (c_45_135 && !c_g_45_135) ? f_e_45_135 : 0.0;
    return float4(weight_0, weight_90, weight_45, weight_135);
}

float CalcLTI(float p0, float p1, float p2, float p3, float p4, float p5, int phase_index)
{
    bool selector = (phase_index <= 64 / 2);
    float sel = selector ? p0 : p3;
    float a_min = min(min(p1, p2), sel);
    float a_max = max(max(p1, p2), sel);
    sel = selector ? p2 : p5;
    float b_min = min(min(p3, p4), sel);
    float b_max = max(max(p3, p4), sel);
    float a_cont = a_max - a_min;
    float b_cont = b_max - b_min;
    float cont_ratio = max(a_cont, b_cont) / (min(a_cont, b_cont) + kEps);
    return (1.0 - saturate((cont_ratio - kMinContrastRatio) * kRatioNorm)) * kContrastBoost;
}

float4 GetInterpEdgeMap(float4 edge[4], float phase_frac_x, float phase_frac_y)
{
    float4 h0 = mix(edge[(0) * 2 + (0)], edge[(0) * 2 + (1)], phase_frac_x);
    float4 h1 = mix(edge[(1) * 2 + (0)], edge[(1) * 2 + (1)], phase_frac_x);
    return mix(h0, h1, phase_frac_y);
}

float EvalPoly6(float pxl[6], int phase_int)
{
    float y = 0.0;
    {
        for (int i = 0; i < 6; ++i)
        {
            y += coefficients(phase_int, i).x * pxl[i];
        }
    }
    float y_usm = 0.0;
    {
        for (int i = 0; i < 6; ++i)
        {
            y_usm += coefficients(phase_int, i).y * pxl[i];
        }
    }
    // let's compute a piece-wise ramp based on luma
    float y_scale = 1.0 - saturate((y * (1.0 / 1.0) - kSharpStartY) * kSharpScaleY);
    // scale the ramp to sharpen as a function of luma
    float y_sharpness = y_scale * kSharpStrengthScale + kSharpStrengthMin;
    y_usm *= y_sharpness;
    // scale the ramp to limit USM as a function of luma
    float y_sharpness_limit = (y_scale * kSharpLimitScale + kSharpLimitMin) * y;
    y_usm = min(y_sharpness_limit, max(-y_sharpness_limit, y_usm));
    // reduce ringing
    y_usm *= CalcLTI(pxl[0], pxl[1], pxl[2], pxl[3], pxl[4], pxl[5], phase_int);
    return y + y_usm;
}

float FilterNormal(float p[36], int phase_x_frac_int, int phase_y_frac_int)
{
    float h_acc = 0.0;
    for (int j = 0; j < 6; ++j)
    {
        float v_acc = 0.0;
        for (int i = 0; i < 6; ++i)
        {
            v_acc += p[(i) * 6 + (j)] * coefficients(phase_y_frac_int, i).x;
        }
        h_acc += v_acc * coefficients(phase_x_frac_int, j).x;
    }
    // let's return the sum unpacked -> we can accumulate it later
    return h_acc;
}

float AddDirFilters(float p[36], float phase_x_frac, float phase_y_frac, int phase_x_frac_int, int phase_y_frac_int, float4 w)
{
    float f = 0;
    if (w.x > 0.0)
    {
        // 0 deg filter
        float interp0Deg[6];
        {
                for (int i = 0; i < 6; ++i)
                {
                    interp0Deg[i] = mix(p[(i) * 6 + (2)], p[(i) * 6 + (3)], phase_x_frac);
                }
        }
        f += EvalPoly6(interp0Deg, phase_y_frac_int) * w.x;
    }
    if (w.y > 0.0)
    {
        // 90 deg filter
        float interp90Deg[6];
        {
                for (int i = 0; i < 6; ++i)
                {
                    interp90Deg[i] = mix(p[(2) * 6 + (i)], p[(3) * 6 + (i)], phase_y_frac);
                }
        }
        f += EvalPoly6(interp90Deg, phase_x_frac_int) * w.y;
    }
    if (w.z > 0.0)
    {
        //45 deg filter
        float pphase_b45 = 0.5 + 0.5 * (phase_x_frac - phase_y_frac);
        float temp_interp45Deg[7];
        temp_interp45Deg[1] = mix(p[(2) * 6 + (1)], p[(1) * 6 + (2)], pphase_b45);
        temp_interp45Deg[3] = mix(p[(3) * 6 + (2)], p[(2) * 6 + (3)], pphase_b45);
        temp_interp45Deg[5] = mix(p[(4) * 6 + (3)], p[(3) * 6 + (4)], pphase_b45);
        {
            pphase_b45 = pphase_b45 - 0.5;
            float a = (pphase_b45 >= 0.0) ? p[(0) * 6 + (2)] : p[(2) * 6 + (0)];
            float b = (pphase_b45 >= 0.0) ? p[(1) * 6 + (3)] : p[(3) * 6 + (1)];
            float c = (pphase_b45 >= 0.0) ? p[(2) * 6 + (4)] : p[(4) * 6 + (2)];
            float d = (pphase_b45 >= 0.0) ? p[(3) * 6 + (5)] : p[(5) * 6 + (3)];
            temp_interp45Deg[0] = mix(p[(1) * 6 + (1)], a, abs(pphase_b45));
            temp_interp45Deg[2] = mix(p[(2) * 6 + (2)], b, abs(pphase_b45));
            temp_interp45Deg[4] = mix(p[(3) * 6 + (3)], c, abs(pphase_b45));
            temp_interp45Deg[6] = mix(p[(4) * 6 + (4)], d, abs(pphase_b45));
        }
        float interp45Deg[6];
        float pphase_p45 = phase_x_frac + phase_y_frac;
        if (pphase_p45 >= 1)
        {
                for (int i = 0; i < 6; i++)
                {
                    interp45Deg[i] = temp_interp45Deg[i + 1];
                }
            pphase_p45 = pphase_p45 - 1;
        }
        else
        {
                for (int i = 0; i < 6; i++)
                {
                    interp45Deg[i] = temp_interp45Deg[i];
                }
        }
        f += EvalPoly6(interp45Deg, int(pphase_p45 * 64)) * w.z;
    }
    if (w.w > 0.0)
    {
        //135 deg filter
        float pphase_b135 = 0.5 * (phase_x_frac + phase_y_frac);
        float temp_interp135Deg[7];
        temp_interp135Deg[1] = mix(p[(3) * 6 + (1)], p[(4) * 6 + (2)], pphase_b135);
        temp_interp135Deg[3] = mix(p[(2) * 6 + (2)], p[(3) * 6 + (3)], pphase_b135);
        temp_interp135Deg[5] = mix(p[(1) * 6 + (3)], p[(2) * 6 + (4)], pphase_b135);
        {
            pphase_b135 = pphase_b135 - 0.5;
            float a = (pphase_b135 >= 0.0) ? p[(5) * 6 + (2)] : p[(3) * 6 + (0)];
            float b = (pphase_b135 >= 0.0) ? p[(4) * 6 + (3)] : p[(2) * 6 + (1)];
            float c = (pphase_b135 >= 0.0) ? p[(3) * 6 + (4)] : p[(1) * 6 + (2)];
            float d = (pphase_b135 >= 0.0) ? p[(2) * 6 + (5)] : p[(0) * 6 + (3)];
            temp_interp135Deg[0] = mix(p[(4) * 6 + (1)], a, abs(pphase_b135));
            temp_interp135Deg[2] = mix(p[(3) * 6 + (2)], b, abs(pphase_b135));
            temp_interp135Deg[4] = mix(p[(2) * 6 + (3)], c, abs(pphase_b135));
            temp_interp135Deg[6] = mix(p[(1) * 6 + (4)], d, abs(pphase_b135));
        }
        float interp135Deg[6];
        float pphase_p135 = 1 + (phase_x_frac - phase_y_frac);
        if (pphase_p135 >= 1)
        {
                for (int i = 0; i < 6; ++i)
                {
                    interp135Deg[i] = temp_interp135Deg[i + 1];
                }
            pphase_p135 = pphase_p135 - 1;
        }
        else
        {
                for (int i = 0; i < 6; ++i)
                {
                    interp135Deg[i] = temp_interp135Deg[i];
                }
        }
        f += EvalPoly6(interp135Deg, int(pphase_p135 * 64)) * w.w;
    }
    return f;
}

half4 main(float2 position)
{
    float2 source_position = (position - destination_origin) * destination_to_source - 0.5;
    float2 anchor = floor(source_position);
    float2 phase = fract(source_position);
    int x_phase = int(phase.x * 64.0);
    int y_phase = int(phase.y * 64.0);

    float p[36];
    for (int y = 0; y < 6; ++y) {
        for (int x = 0; x < 6; ++x) {
            float2 texel = clamp(anchor + float2(x - 2, y - 2), float2(0), source_size - 1.0);
            p[y * 6 + x] = luminance(source.eval(texel + 0.5).rgb);
        }
    }
    float4 edges[4];
    edges[0] = GetEdgeMap(p[7], p[8], p[9], p[13], p[14], p[15], p[19], p[20], p[21]);
    edges[1] = GetEdgeMap(p[8], p[9], p[10], p[14], p[15], p[16], p[20], p[21], p[22]);
    edges[2] = GetEdgeMap(p[13], p[14], p[15], p[19], p[20], p[21], p[25], p[26], p[27]);
    edges[3] = GetEdgeMap(p[14], p[15], p[16], p[20], p[21], p[22], p[26], p[27], p[28]);
    float4 directions = GetInterpEdgeMap(edges, phase.x, phase.y);
    float normal = FilterNormal(p, x_phase, y_phase);
    float y = normal * (1.0 - dot(directions, float4(1.0)))
        + AddDirFilters(p, phase.x, phase.y, x_phase, y_phase, directions);

    // Use bilinear chroma and alpha. Keep color within the premultiplied range.
    float4 original = linear_source.eval(clamp(source_position + 0.5, float2(0.5), source_size - 0.5));
    float3 rgb = original.rgb + (y - luminance(original.rgb));
    return half4(clamp(rgb, 0.0, original.a), original.a);
}
)";

}
