#version 310 es
precision highp float;
precision highp int;
layout(location = COLOR0) in vec4 v_color;
layout(location = TEXCOORD0) in vec2 v_texCoord;
layout(binding = 0) uniform sampler2D u_tex0;
layout(binding = 0) uniform fs_ub { vec2 u_texel; vec3 u_border; };
layout(location = SV_Target0) out vec4 FragColor;
void main()
{
    float alpha = texture(u_tex0, v_texCoord).a;
    float edge = 0.0;
    for (int i = 0; i < 12; ++i)
    {
        float angle = float(i) * 0.5235987756;
        edge = max(edge, texture(u_tex0, v_texCoord + vec2(cos(angle), sin(angle)) * u_texel).a);
    }
    if (alpha < 1.0 && edge >= 0.3)
        FragColor = vec4(u_border, 1.0) * v_color;
    else
        FragColor = vec4(vec3(216.0, 56.0, 64.0) / 255.0 * alpha, alpha) * v_color;
}
