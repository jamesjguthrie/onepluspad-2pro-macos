// SPDX-License-Identifier: BSD-2-Clause-Patent
#version 450
// t30vk's vertex-buffer check: the interpolated colour
layout(location = 0) in vec4 v_color;
layout(location = 0) out vec4 o;
void main()
{
   o = v_color;
}
