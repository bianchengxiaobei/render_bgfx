$input v_worldPos

#include "common/common.sc"

uniform vec4 u_planarShadow;

void main()
{
    const float coverage = clamp(u_planarShadow.x, 0.0, 1.0);
    gl_FragColor = vec4(coverage, coverage, coverage, coverage);
}