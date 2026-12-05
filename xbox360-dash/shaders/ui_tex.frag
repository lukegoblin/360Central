#version 450
// 2D UI quad fragment shader (samples bound texture and modulates by vertex RGBA).
layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;

layout(set = 0, binding = 0) uniform sampler2D s_tex;

layout(location = 0) out vec4 o_color;

void main()
{
    o_color = texture(s_tex, v_uv) * v_color;
}
