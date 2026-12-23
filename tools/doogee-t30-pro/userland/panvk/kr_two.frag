// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// copybench's kill-rule cases: one colour to the first target, the same with red and green exchanged to the second
layout(push_constant) uniform P { layout(offset = 16) vec4 color; } p;
layout(location = 0) out vec4 a;
layout(location = 1) out vec4 b;
void main() { a = p.color; b = p.color.grba; }
