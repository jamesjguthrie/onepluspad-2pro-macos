// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// t30vk's second draw checks: rect.vert with a depth from the push constants (rect at 0, colour at 16 for the fragment shader, z at 32)
layout(push_constant) uniform P { vec4 rect; vec4 color; float z; } p;
void main()
{
   const ivec2 c[6] = ivec2[](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 0), ivec2(1, 1), ivec2(0, 1));
   ivec2 k = c[gl_VertexIndex];
   gl_Position = vec4(k.x == 0 ? p.rect.x : p.rect.z, k.y == 0 ? p.rect.y : p.rect.w, p.z, 1.0);
}
