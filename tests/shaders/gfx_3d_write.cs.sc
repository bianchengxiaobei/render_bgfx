#include "bgfx_compute.sh"

IMAGE3D_WO(s_voxelsOut, rgba16f, 0);

NUM_THREADS(4, 4, 4)

void main()
{
    const ivec3 voxel = ivec3(gl_GlobalInvocationID);
    if (any(greaterThanEqual(voxel, imageSize(s_voxelsOut))))
    {
        return;
    }

    const float value = (float(voxel.x) + float(voxel.y) * 4.0 + float(voxel.z) * 16.0 + 1.0) / 65.0;
    imageStore(s_voxelsOut, voxel, vec4(value, 1.0 - value, 0.5, 1.0));
}