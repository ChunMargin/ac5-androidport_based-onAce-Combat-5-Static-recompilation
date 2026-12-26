#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec3 in_stq;
layout(location = 3) in float in_fog;
layout(location = 4) in uint in_round_uv;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec3 v_stq;
layout(location = 2) out float v_fog;
layout(location = 3) flat out uint v_round_uv;

#include "gs_push.glsl"

void main() {
    v_color = in_color / 128.0;
    v_stq   = in_stq;
    v_fog   = in_fog;
    v_round_uv = in_round_uv;
    gl_PointSize = pc.point_size;
    gl_Position = vec4(in_pos.x * pc.inv_size.x - 1.0,
                       in_pos.y * pc.inv_size.y - 1.0,
                       in_pos.z, 1.0);
}
