// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// gpubench: 256 dependent vec4 multiply-adds (1024 FMA) per pixel, from the colour in the push constants
layout(push_constant) uniform P { layout(offset = 16) vec4 color; } p;
layout(location = 0) out vec4 o;
void main()
{
   vec4 v = p.color + gl_FragCoord.xyxy * 1e-4;
   for (int i = 0; i < 256; i++) v = v * vec4(0.999) + vec4(1e-4);
   o = v;
}
