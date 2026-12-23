// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// copybench: WindowServer's plain copy: the texel under the pixel, no filtering
layout(set = 0, binding = 0) uniform sampler2D s;
layout(location = 0) out vec4 o;
void main() { o = texelFetch(s, ivec2(gl_FragCoord.xy), 0); }
