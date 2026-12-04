#version 310 es
precision highp float;
precision highp int;
layout(location = COLOR0) in vec4 v_color;
layout(location = TEXCOORD0) in vec2 v_texCoord;
layout(binding = 0) uniform sampler2D u_tex0;
layout(binding = 0) uniform fs_ub { vec3 u_ghostColor; };
layout(location = SV_Target0) out vec4 FragColor;
void main()
{
    float alpha = texture(u_tex0, v_texCoord).a * v_color.a;
    FragColor = vec4(u_ghostColor * alpha, alpha);
}
