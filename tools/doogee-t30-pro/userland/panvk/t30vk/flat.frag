// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// t30vk's draw check: one colour from the push constants (after rect.vert's 16 bytes)
layout(push_constant) uniform P { layout(offset = 16) vec4 color; } p;
layout(location = 0) out vec4 o;
void main()
{
   o = p.color;
}
