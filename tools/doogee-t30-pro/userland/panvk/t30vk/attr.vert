// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// t30vk's vertex-buffer check: position and colour from a vertex buffer, the colour passed on as a varying
layout(location = 0) in vec2 pos;
layout(location = 1) in vec4 color;
layout(location = 0) out vec4 v_color;
void main()
{
   gl_Position = vec4(pos, 0.0, 1.0);
   v_color = color;
}
