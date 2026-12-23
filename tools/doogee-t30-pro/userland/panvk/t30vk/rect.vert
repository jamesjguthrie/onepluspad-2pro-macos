// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// t30vk's draw check: two triangles (6 vertices, no vertex buffer) covering the rectangle rect = (x0, y0, x1, y1) in NDC
layout(push_constant) uniform P { vec4 rect; } p;
void main()
{
   const ivec2 c[6] = ivec2[](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 0), ivec2(1, 1), ivec2(0, 1));
   ivec2 k = c[gl_VertexIndex];
   gl_Position = vec4(k.x == 0 ? p.rect.x : p.rect.z, k.y == 0 ? p.rect.y : p.rect.w, 0.0, 1.0);
}
