// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
layout(push_constant) uniform P { vec4 rect; vec4 c0; vec4 c1; float z; float kill; } p;
void main() {
   vec2 c = vec2((0x32 >> gl_VertexIndex) & 1, (0x2c >> gl_VertexIndex) & 1);
   gl_Position = vec4(mix(p.rect.xy, p.rect.zw, c), p.z, 1.0);
}
