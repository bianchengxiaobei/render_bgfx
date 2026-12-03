#include "bgfx_compute.sh"

SAMPLER3D(s_voxels, 0);
IMAGE2D_WO(s_resultOut, rgba8, 1);

NUM_THREADS(4, 4, 1)

void main()
{
    const ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(pixel, imageSize(s_resultOut))))
    {
        return;
    }

    const vec3 uvw = vec3((float(pixel.x) + 0.5) / 4.0, (float(pixel.y) + 0.5) / 4.0, 0.375);
    const float value = texture3DLod(s_voxels, uvw, 0.0).r;
    imageStore(s_resultOut, pixel, vec4(value, value, value, 1.0));
}