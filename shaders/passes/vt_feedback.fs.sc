$input v_texcoord0

#include "common/common.sc"

void main()
{
    vec2 dx = dFdx(v_texcoord0);
    vec2 dy = dFdy(v_texcoord0);
    float resolution = max(u_virtualtexture_params.x, u_virtualtexture_params.y);
    float lod = log2(max(length(dx), length(dy)) * resolution) + u_virtualtexture_layer.z;
    float mip = floor(clamp(lod, 0.0, max(u_virtualtexture_layer.x - 1.0, 0.0)));
    vec2 pages = max(ceil(max(u_virtualtexture_params.zw, vec2(1.0, 1.0)) / exp2(mip)),
                     vec2(1.0, 1.0));
    vec2 page = clamp(floor(clamp(v_texcoord0, vec2(0.0, 0.0), vec2(1.0, 1.0)) * pages),
                      vec2(0.0, 0.0), pages - vec2(1.0, 1.0));
    gl_FragColor = vec4(page.x / 255.0, page.y / 255.0, mip / 255.0,
                        clamp(u_virtualtexture_flags.w, 0.0, 255.0) / 255.0);
}
