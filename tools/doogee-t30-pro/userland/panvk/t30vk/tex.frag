// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// t30vk's texture check: the texel under each pixel (texture and target have the same size; nearest filtering)
layout(set = 0, binding = 0) uniform sampler2D s;
layout(location = 0) out vec4 o;
void main()
{
   o = texture(s, gl_FragCoord.xy / vec2(textureSize(s, 0)));
}
