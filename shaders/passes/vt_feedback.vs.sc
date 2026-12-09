$input a_position, a_texcoord0
$output v_texcoord0

#include "common/common.sc"

void main()
{
    vec4 worldPosition = mul(u_model[0], vec4(a_position, 1.0));
    gl_Position = mul(u_global_viewProj, worldPosition);
    v_texcoord0 = a_texcoord0;
}
