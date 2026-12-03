#include "bgfx_compute.sh"

SAMPLER2D(s_probeCaptureAtlas, 0);
IMAGE2D_ARRAY_WO(s_probeOutput, rgba32f, 1);

uniform vec4 u_probeConvolveParams; // x: mip width, y: mip height, z: linear roughness, w: atlas x offset
uniform vec4 u_probeConvolveInfo;   // x: face size, y: layer, z: mip, w: unused

#define PROBE_PI 3.14159265358979323846
#define PROBE_SAMPLES 32

vec3 sampleCapture(vec3 direction)
{
    const vec3 d = normalize(direction);
    const float ax = abs(d.x);
    const float ay = abs(d.y);
    const float az = abs(d.z);
    int face = 0;
    float u = 0.0;
    float v = 0.0;
    if (ax >= ay && ax >= az)
    {
        face = d.x >= 0.0 ? 0 : 1;
        u = d.x >= 0.0 ? -d.z / ax : d.z / ax;
        v = -d.y / ax;
    }
    else if (ay >= az)
    {
        face = d.y >= 0.0 ? 2 : 3;
        u = d.x / ay;
        v = d.y >= 0.0 ? d.z / ay : -d.z / ay;
    }
    else
    {
        face = d.z >= 0.0 ? 4 : 5;
        u = d.z >= 0.0 ? d.x / az : -d.x / az;
        v = -d.y / az;
    }

    const int faceSize = int(u_probeConvolveInfo.x);
    const int faceOffset = int(u_probeConvolveParams.w) + face * faceSize;
    const float pixelX = (u * 0.5 + 0.5) * float(faceSize) - 0.5;
    const float pixelY = (0.5 - v * 0.5) * float(faceSize) - 0.5;
    const int x0 = int(floor(pixelX));
    const int y0 = int(floor(pixelY));
    const float fx = pixelX - float(x0);
    const float fy = pixelY - float(y0);
    const int x1 = clamp(x0 + 1, 0, faceSize - 1);
    const int y1 = clamp(y0 + 1, 0, faceSize - 1);
    const int cx0 = clamp(x0, 0, faceSize - 1);
    const int cy0 = clamp(y0, 0, faceSize - 1);
    const vec4 c00 = texelFetch(s_probeCaptureAtlas, ivec2(faceOffset + cx0, cy0), 0);
    const vec4 c10 = texelFetch(s_probeCaptureAtlas, ivec2(faceOffset + x1, cy0), 0);
    const vec4 c01 = texelFetch(s_probeCaptureAtlas, ivec2(faceOffset + cx0, y1), 0);
    const vec4 c11 = texelFetch(s_probeCaptureAtlas, ivec2(faceOffset + x1, y1), 0);
    return mix(mix(c00.rgb, c10.rgb, fx), mix(c01.rgb, c11.rgb, fx), fy);
}

float radicalInverse(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

vec3 importanceSampleGGX(float u1, float u2, float a, vec3 normal)
{
    const float phi = 2.0 * PROBE_PI * u2;
    const float cosTheta = sqrt((1.0 - u1) / (1.0 + (a * a - 1.0) * u1));
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    const vec3 up = abs(normal.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    const vec3 tangent = normalize(cross(up, normal));
    const vec3 bitangent = cross(normal, tangent);
    const vec3 local = tangent * (sinTheta * cos(phi)) + bitangent * (sinTheta * sin(phi)) +
                       normal * cosTheta;
    return normalize(local);
}

NUM_THREADS(8, 8, 1)
void main()
{
    const ivec2 dst = ivec2(gl_GlobalInvocationID.xy);
    const int mipWidth = int(u_probeConvolveParams.x);
    const int mipHeight = int(u_probeConvolveParams.y);
    if (dst.x >= mipWidth || dst.y >= mipHeight)
    {
        return;
    }

    const float u = (float(dst.x) + 0.5) / float(mipWidth);
    const float v = (float(dst.y) + 0.5) / float(mipHeight);
    const float phi = (u - 0.5) * 2.0 * PROBE_PI;
    const float theta = v * PROBE_PI;
    const float sinTheta = sin(theta);
    const vec3 normal = vec3(sinTheta * sin(phi), cos(theta), sinTheta * cos(phi));

    vec3 color;
    if (u_probeConvolveInfo.z < 0.5)
    {
        color = sampleCapture(normal);
    }
    else
    {
        const float roughness = u_probeConvolveParams.z;
        const float a = roughness * roughness;
        vec3 sum = vec3(0.0, 0.0, 0.0);
        float weight = 0.0;
        for (int sampleIndex = 0; sampleIndex < PROBE_SAMPLES; ++sampleIndex)
        {
            const float u1 = (float(sampleIndex) + 0.5) / float(PROBE_SAMPLES);
            const float u2 = radicalInverse(uint(sampleIndex));
            const vec3 halfway = importanceSampleGGX(u1, u2, a, normal);
            const vec3 light = normalize(halfway * (2.0 * dot(normal, halfway)) - normal);
            const float nDotL = max(dot(normal, light), 0.0);
            if (nDotL > 0.0)
            {
                sum += sampleCapture(light) * nDotL;
                weight += nDotL;
            }
        }
        color = weight > 1.0e-8 ? sum / weight : sampleCapture(normal);
    }

    imageStore(s_probeOutput, ivec3(dst.x, dst.y, int(u_probeConvolveInfo.y)), vec4(color, 1.0));
}