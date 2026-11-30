#version 300 es
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

// FidelityFX FSR 1.0 RCAS on the decoder's own Y'CbCr samples, for GPUs with GL_EXT_YUV_target.
// Reading them unconverted makes the five taps cheap enough to skip the copy rcas.frag needs.
// Only luma is sharpened: chroma has half the resolution in the stream. STANDARD is replaced by
// the encoding's GL_EXT_YUV_target name before compiling.
#extension GL_OES_EGL_image_external_essl3 : require
#extension GL_EXT_YUV_target : require
precision mediump float;

uniform __samplerExternal2DY2YEXT uSource;
uniform float uSharpness; // scales the lobe: 0 leaves the picture as is, 1 is RCAS at 0 stops
in highp vec2 vUv;
in highp vec4 vUvBH;
in highp vec4 vUvDF;
out vec4 outColor;

const float limit = 0.25 - 1.0 / 16.0;

// Video range luma, 16 to 235, as 0 to 1.
float luma(float y)
{
	return clamp((y - 16.0 / 255.0) * (255.0 / 219.0), 0.0, 1.0);
}

void main()
{
	//    b
	//  d e f
	//    h
	vec3 yuv = texture(uSource, vUv).rgb;
	float b = luma(texture(uSource, vUvBH.xy).r);
	float h = luma(texture(uSource, vUvBH.zw).r);
	float d = luma(texture(uSource, vUvDF.xy).r);
	float f = luma(texture(uSource, vUvDF.zw).r);
	float e = luma(yuv.r);

	float mn4 = min(min(b, d), min(f, h));
	float mx4 = max(max(b, d), max(f, h));
	// As in rcas.frag, the denominators stay off zero.
	float hitMin = min(mn4, e) / max(4.0 * mx4, 1.0 / 256.0);
	float hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, -1.0 / 256.0);
	float lobe = max(-limit, min(max(-hitMin, hitMax), 0.0)) * uSharpness;

	float sharp = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
	yuv.r = sharp * (219.0 / 255.0) + 16.0 / 255.0;
	outColor = vec4(yuv_2_rgb(yuv, STANDARD), 1.0);
}
