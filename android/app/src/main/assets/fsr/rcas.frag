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

// FidelityFX FSR 1.0 RCAS with denoise, ported to OpenGL ES 3 at half precision. The lobe
// comes from luma (stored in alpha by the copy pass) and sharpens all three channels: AMD's
// per-channel limiter triples this work, which a Mali-G31 cannot afford at 1080p.
// Denoise keeps compression noise in the stream from being sharpened.
precision mediump float;

uniform sampler2D uSource; // screen-sized, luma in alpha
uniform float uSharpness; // exp2(-stops); 1.0 is the most
in highp vec2 vUv;
out vec4 outColor;

const float limit = 0.25 - 1.0 / 16.0;

void main()
{
	//    b
	//  d e f
	//    h
	vec4 b = textureOffset(uSource, vUv, ivec2(0, -1));
	vec4 d = textureOffset(uSource, vUv, ivec2(-1, 0));
	vec4 e = texture(uSource, vUv);
	vec4 f = textureOffset(uSource, vUv, ivec2(1, 0));
	vec4 h = textureOffset(uSource, vUv, ivec2(0, 1));

	float mn4 = min(min(b.a, d.a), min(f.a, h.a));
	float mx4 = max(max(b.a, d.a), max(f.a, h.a));
	// AMD's reciprocals of zero rely on D3D's NaN-dropping max(); here the denominators stay off zero.
	float hitMin = min(mn4, e.a) / max(4.0 * mx4, 1.0 / 256.0);
	float hitMax = (1.0 - max(mx4, e.a)) / min(4.0 * mn4 - 4.0, -1.0 / 256.0);
	float lobe = max(-limit, min(max(-hitMin, hitMax), 0.0)) * uSharpness;

	float range = max(mx4, e.a) - min(mn4, e.a);
	lobe *= -0.5 * clamp(abs(0.25 * (b.a + d.a + f.a + h.a) - e.a) / max(range, 1.0 / 256.0), 0.0, 1.0) + 1.0;

	outColor = vec4((lobe * (b.rgb + d.rgb + f.rgb + h.rgb) + e.rgb) / (4.0 * lobe + 1.0), 1.0);
}
