#version 310 es
precision highp float;
precision highp int;

layout(location = COLOR0) in vec4 v_color;
layout(location = TEXCOORD0) in vec2 v_texCoord;
layout(binding = 0) uniform sampler2D u_tex0;
layout(binding = 0) uniform fs_ub { float u_intensity; float u_stateIntensity; };
layout(location = SV_Target0) out vec4 FragColor;

void main()
{
    vec4 color = v_color * texture(u_tex0, v_texCoord);
    FragColor = vec4(color.rgb * u_intensity, color.a * u_stateIntensity);
}
