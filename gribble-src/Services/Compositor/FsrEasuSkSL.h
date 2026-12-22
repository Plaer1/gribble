/*
 * Adapted from AMD FidelityFX Super Resolution 1, FsrEasuF in ffx_fsr1.h.
 * https://github.com/GPUOpen-Effects/FidelityFX-FSR/blob/a21ffb8f6c13233ba336352bdff293894c706575/ffx-fsr/ffx_fsr1.h
 * Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

namespace Compositor {

// EASU is FSR 1's spatial upscaling pass. Unlike AMD's compute shader, SkSL uses
// individual texel samples here. Canvas alpha is interpolated separately.
inline constexpr auto fsr_easu_sksl = R"(
    uniform shader source;
    uniform float2 destination_origin;
    uniform float2 destination_to_source;
    uniform float2 source_size;

    float4 tap(float2 p)
    {
        return source.eval(clamp(p, float2(0), source_size - 1) + 0.5);
    }

    float luma(float4 c)
    {
        return 0.5 * (c.r + c.b) + c.g;
    }

    float3 gradient(float a, float b, float c, float d, float e)
    {
        float2 direction = float2(d - b, e - a);
        float2 local_max = max(abs(float2(d, e) - c), abs(float2(b, a) - c));
        float2 strength = clamp(abs(direction) / max(local_max, float2(1e-6)), 0, 1);
        return float3(direction, dot(strength, strength));
    }

    float weight(float2 offset, float2 direction, float2 stretch, float lobe)
    {
        float2 rotated = float2(dot(offset, direction), dot(offset, float2(-direction.y, direction.x)));
        float2 stretched = rotated * stretch;
        float distance_squared = min(dot(stretched, stretched), 1 / lobe);
        float base = (2.0 / 5.0) * distance_squared - 1;
        float window = lobe * distance_squared - 1;
        return ((25.0 / 16.0) * base * base - (25.0 / 16.0 - 1)) * window * window;
    }

    half4 main(float2 position)
    {
        float2 source_position = (position - destination_origin) * destination_to_source - 0.5;
        float2 anchor = floor(source_position);
        float2 t = source_position - anchor;

        float4 b = tap(anchor + float2( 0, -1));
        float4 c = tap(anchor + float2( 1, -1));
        float4 e = tap(anchor + float2(-1,  0));
        float4 f = tap(anchor);
        float4 g = tap(anchor + float2( 1,  0));
        float4 h = tap(anchor + float2( 2,  0));
        float4 i = tap(anchor + float2(-1,  1));
        float4 j = tap(anchor + float2( 0,  1));
        float4 k = tap(anchor + float2( 1,  1));
        float4 l = tap(anchor + float2( 2,  1));
        float4 n = tap(anchor + float2( 0,  2));
        float4 o = tap(anchor + float2( 1,  2));

        float3 top = mix(gradient(luma(b), luma(e), luma(f), luma(g), luma(j)),
                         gradient(luma(c), luma(f), luma(g), luma(h), luma(k)), t.x);
        float3 bottom = mix(gradient(luma(f), luma(i), luma(j), luma(k), luma(n)),
                            gradient(luma(g), luma(j), luma(k), luma(l), luma(o)), t.x);
        float3 edge = mix(top, bottom, t.y);
        float2 direction = dot(edge.xy, edge.xy) < 1.0 / 32768.0 ? float2(1, 0) : normalize(edge.xy);
        float strength = edge.z * edge.z * 0.25;
        float diagonal_stretch = 1 / max(abs(direction.x), abs(direction.y));
        float2 stretch = float2(mix(1, diagonal_stretch, strength), mix(1, 0.5, strength));
        float lobe = mix(0.5, 0.21, strength);

        float4 first_weights = float4(
            weight(float2( 0, -1) - t, direction, stretch, lobe),
            weight(float2( 1, -1) - t, direction, stretch, lobe),
            weight(float2(-1,  0) - t, direction, stretch, lobe),
            weight(              - t, direction, stretch, lobe));
        float4 middle_weights = float4(
            weight(float2( 1,  0) - t, direction, stretch, lobe),
            weight(float2( 2,  0) - t, direction, stretch, lobe),
            weight(float2(-1,  1) - t, direction, stretch, lobe),
            weight(float2( 0,  1) - t, direction, stretch, lobe));
        float4 last_weights = float4(
            weight(float2( 1,  1) - t, direction, stretch, lobe),
            weight(float2( 2,  1) - t, direction, stretch, lobe),
            weight(float2( 0,  2) - t, direction, stretch, lobe),
            weight(float2( 1,  2) - t, direction, stretch, lobe));

        float3 rgb = (b.rgb * first_weights.x + c.rgb * first_weights.y + e.rgb * first_weights.z + f.rgb * first_weights.w
                    + g.rgb * middle_weights.x + h.rgb * middle_weights.y + i.rgb * middle_weights.z + j.rgb * middle_weights.w
                    + k.rgb * last_weights.x + l.rgb * last_weights.y + n.rgb * last_weights.z + o.rgb * last_weights.w)
                    / dot(first_weights + middle_weights + last_weights, float4(1));
        rgb = clamp(rgb, min(min(f.rgb, g.rgb), min(j.rgb, k.rgb)), max(max(f.rgb, g.rgb), max(j.rgb, k.rgb)));
        float alpha = mix(mix(f.a, g.a, t.x), mix(j.a, k.a, t.x), t.y);
        return half4(clamp(rgb, 0, alpha), alpha);
    }
)";

// FSR 1's separate RCAS sharpening pass. Run after EASU on device-size pixels.
inline constexpr auto fsr_rcas_sksl = R"(
    uniform shader source;
    uniform float2 destination_origin;
    uniform float2 destination_to_source;
    uniform float2 source_offset;

    half4 main(float2 position)
    {
        float2 p = floor((position - destination_origin) * destination_to_source + source_offset) + 0.5;
        float4 center = source.eval(p);
        float3 top = source.eval(p + float2(0, -1)).rgb;
        float3 left = source.eval(p + float2(-1, 0)).rgb;
        float3 right = source.eval(p + float2(1, 0)).rgb;
        float3 bottom = source.eval(p + float2(0, 1)).rgb;
        float3 ring_min = min(min(top, left), min(right, bottom));
        float3 ring_max = max(max(top, left), max(right, bottom));

        float3 hit_min = min(ring_min, center.rgb) / max(4.0 * ring_max, float3(1e-6));
        float3 hit_max = (max(ring_max, center.rgb) - 1.0) / max(4.0 * (1.0 - ring_min), float3(1e-6));
        float3 limiter = max(-hit_min, hit_max);
        // Fixed half-stop sharpness attenuation, matching FsrRcasCon(0.5).
        float lobe = clamp(max(max(limiter.r, limiter.g), limiter.b), -0.1875, 0.0) * 0.7071067812;
        float3 rgb = (lobe * (top + left + right + bottom) + center.rgb) / (4.0 * lobe + 1.0);
        return half4(clamp(rgb, 0.0, center.a), center.a);
    }
)";

}
