$input a_position
$output v_worldPos

#include "common/common.sc"

void main()
{
    gl_Position = mul(u_global_viewProj, vec4(a_position, 1.0));
    v_worldPos = a_position;
}