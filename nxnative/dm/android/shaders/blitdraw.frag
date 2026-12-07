#version 450
// Android port: a texture blit between formats drawn instead of made with transfer commands (gfx_vk_exec_copies.inc blit_draw), into a view of the destination in the
// texture's own format (an sRGB view of a UNORM image encodes as a transfer through an sRGB image did). The source texel is an affine map of the pixel's centre
// (m.xy: scale, m.zw: offset, in normalized coordinates of the source level; mirrors are negative scales); the source view is that one level, sampled at level 0
layout(push_constant) uniform R { vec4 m; } r;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(location = 0) out vec4 color;
void main() { color = textureLod(src, gl_FragCoord.xy * r.m.xy + r.m.zw, 0.0); }
