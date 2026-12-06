#version 450
// Unified 2D/3D clip-space UI vertex shader.
// 2D UI passes (ndc_x, ndc_y, 0.0, 1.0); 3D game disc boxes pass real perspective clip-space (cx, cy, cz, cw)
// so Xenos performs true hardware perspective-correct texture interpolation (u/w, v/w) with zero affine warping.
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_color;
layout(location = 2) in vec2 a_uv;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec2 v_uv;

void main()
{
    gl_Position = a_pos;
    v_color = a_color;
    v_uv = a_uv;
}
