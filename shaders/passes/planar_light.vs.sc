$input a_position, a_color0, a_texcoord0
$output v_color0, v_texcoord0, v_worldPos

#include "common/common.sc"

uniform mat4 u_planarModel;

void main()
{
    const vec4 worldPos = mul(u_planarModel, vec4(a_position, 1.0));
    gl_Position = mul(u_global_viewProj, worldPos);
    v_color0 = a_color0;
    v_texcoord0 = a_texcoord0;
    v_worldPos = worldPos.xyz;
}