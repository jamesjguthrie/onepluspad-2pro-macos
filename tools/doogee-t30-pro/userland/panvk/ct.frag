// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
layout(push_constant) uniform P { vec4 rect; vec4 c0; vec4 c1; float z; float kill; } p;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
void main() { if (p.kill > 0.5) discard; o0 = p.c0; o1 = p.c1; }
