$input v_texcoord0

#include "common/common.sc"
#include "lighting/environment.sc"

SAMPLER2D(s_bakedIndirect, 13);
SAMPLER2D(s_waterFoamTexture, 12);
SAMPLER2D(s_waterFoamMaskTexture, 8);
SAMPLER2D(s_waterMaskTexture, 3);
SAMPLER2D(s_waterLargeCurrentTexture, 4);
SAMPLER2D(s_waterRipplesCurrentTexture, 5);
SAMPLER2D(s_refractionSourceDepth, 0);
SAMPLER2D(s_refractionPreColor, 1);
SAMPLER2D(s_distortionMap, 2);
uniform vec4 u_bakedGICompositeMode;
uniform vec4 u_waterParams;
uniform vec4 u_waterExtinction;
uniform vec4 u_waterScattering;
uniform vec4 u_waterSurface;
uniform vec4 u_waterSurfaceColor;
uniform vec4 u_waterSurfaceWave;
uniform vec4 u_waterSurfaceRefraction;
uniform vec4 u_waterSurfaceFade;
uniform vec4 u_waterWind;
uniform vec4 u_waterCurrent;
uniform mat4 u_waterCurrentDecal;
uniform vec4 u_waterBands;
uniform vec4 u_waterBandFade;
uniform vec4 u_waterBandFade2;
uniform vec4 u_waterCaustics;
uniform vec4 u_waterFoam;
uniform vec4 u_waterFoamColor;
uniform vec4 u_waterFoam2;
uniform vec4 u_waterFoamMask;
uniform vec4 u_waterMask;
uniform vec4 u_waterMaskRemap;
uniform vec4 u_waterLargeCurrent;
uniform vec4 u_waterLargeCurrentParams;
uniform vec4 u_waterRipplesCurrent;
uniform vec4 u_waterRipplesCurrentParams;

float hbgColorPyramidGaussianWeight(float index)
{
    if (index < 0.5) return 0.27343750;
    if (index < 1.5) return 0.21875000;
    if (index < 2.5) return 0.10937500;
    if (index < 3.5) return 0.03125000;
    return 0.00390625;
}

vec3 hbgWaterWorldPosition(vec2 uv, float depth)
{
    const vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const vec4 clip = vec4(ndc, depth, 1.0);
    vec4 world = mul(u_global_invViewProj, clip);
    return world.xyz / max(world.w, 1.0e-6);
}

float hbgWaterPathLength(vec3 cameraPos, vec3 worldPos, float waterHeight)
{
    const float cameraHeight = cameraPos.y - waterHeight;
    const float worldHeight = worldPos.y - waterHeight;
    const float rayLength = length(worldPos - cameraPos);

    if (cameraHeight < 0.0)
    {
        if (worldHeight <= 0.0)
        {
            return rayLength;
        }
        const float denom = worldPos.y - cameraPos.y;
        const float t = denom != 0.0 ? clamp((waterHeight - cameraPos.y) / denom, 0.0, 1.0) : 0.0;
        return rayLength * t;
    }

    if (worldHeight >= 0.0)
    {
        return 0.0;
    }
    const float denom = worldPos.y - cameraPos.y;
    const float t = denom != 0.0 ? clamp((waterHeight - cameraPos.y) / denom, 0.0, 1.0) : 0.0;
    return rayLength * (1.0 - t);
}

float hbgWaterSurfaceDistance(vec3 cameraPos, vec3 rayEnd, float waterHeight, out bool valid)
{
    valid = false;
    const float denom = rayEnd.y - cameraPos.y;
    if (abs(denom) < 1.0e-6)
    {
        return 0.0;
    }
    const float t = (waterHeight - cameraPos.y) / denom;
    valid = t > 1.0e-5 && t < 1.0 - 1.0e-5;
    return valid ? t : 0.0;
}

// HDRP SampleWaterSurface.hlsl EvaluateWaterMask: world XZ -> extent/offset
// UV, then remap the RGB band weights. In the non-decal path the alpha channel
// is forced to 1, so this v1 uses RGB only.
vec3 hbgWaterMask(vec3 surfacePos)
{
    if (u_waterMaskRemap.z <= 0.5)
    {
        return vec3(1.0, 1.0, 1.0);
    }
    const vec2 maskUV = (surfacePos.xz - u_waterMask.zw) * u_waterMask.xy + vec2(0.5, 0.5);
    const vec3 sample = texture2D(s_waterMaskTexture, maskUV).rgb;
    return clamp(vec3(u_waterMaskRemap.x, u_waterMaskRemap.x, u_waterMaskRemap.x) +
                 sample * u_waterMaskRemap.y, 0.0, 1.0);
}

float hbgWaterBandScale()
{
    // Pool and River use HDRP preset/constant patch sizes instead of the
    // generic Ocean waveScale. River repetitionSize is packed into
    // u_waterSurfaceRefraction.z.
    if (u_waterSurfaceWave.w > 1.5)
    {
        return 1.0 / 10.0;
    }
    if (u_waterSurfaceWave.w > 0.5)
    {
        return 1.0 / max(u_waterSurfaceRefraction.z, 1.0e-3);
    }
    return max(u_waterSurfaceWave.x, 1.0e-4);
}

float hbgWaterLargeWindAmplitude()
{
    // HDRP patchWindSpeed drives the Phillips spectrum for the large bands.
    // The CPU normalizes an explicit largeWindSpeed against the surface preset
    // (Ocean 30 km/h, River 17.5 km/h); omitted values remain at the historical
    // procedural amplitude.
    return clamp(max(u_waterWind.y, 0.0), 0.0, 4.0);
}

float hbgWaterRipplesWindAmplitude()
{
    // HDRP patchWindSpeed drives the Phillips spectrum; this v1 normalizes the
    // ripples band against the HDRP default 8 km/h. The large-band equivalent
    // is carried in u_waterWind.y.
    return clamp(max(u_waterWind.x, 0.0) * 0.125, 0.0, 4.0);
}

float hbgWaterLargeChaos()
{
    return clamp(u_waterWind.z, 0.0, 1.0);
}

float hbgWaterRipplesChaos()
{
    return clamp(u_waterWind.w, 0.0, 1.0);
}

float hbgWaterChaosAngle(float baseAngle, float chaos, vec2 p, float seed)
{
    const vec2 q = p * 4.0;
    const float warp = sin(q.x * 0.37 + q.y * 0.23 + seed) * 0.5 +
                       sin(q.x * 0.11 - q.y * 0.29 + seed * 1.7) * 0.5;
    return baseAngle + warp * clamp(chaos, 0.0, 1.0) * 1.4;
}

float hbgWaterCurrentAngleFromMap(vec3 encoded, float groupOrientation, float baseAngle, float influence)
{
    // HDRP EvaluateAngle() turns the map direction into an angle relative to
    // the group orientation, then rotates the wave direction by that delta.
    // B is the per-texel influence weight; keep chaos/orientation intact at
    // partial influence instead of snapping to an absolute map angle.
    const float weight = clamp(influence, 0.0, 1.0) * clamp(encoded.z, 0.0, 1.0);
    if (weight <= 1.0e-4) {
        return baseAngle;
    }
    const vec2 direction = encoded.xy * 2.0 - 1.0;
    if (dot(direction, direction) <= 1.0e-6) {
        return baseAngle;
    }
    const float mapAngle = atan2(direction.y, direction.x);
    const float delta = mapAngle - groupOrientation;
    return baseAngle + atan2(sin(delta), cos(delta)) * weight;
}

vec2 hbgWaterCurrentUV(vec3 surfacePos, vec4 region, float decalEnabled)
{
    if (decalEnabled > 0.5) {
        const vec3 local = mul(u_waterCurrentDecal, vec4(surfacePos, 1.0)).xyz;
        if (abs(local.x) > 0.5 || abs(local.z) > 0.5) {
            return vec2(2.0, 2.0);
        }
        return local.xz + vec2(0.5, 0.5);
    }
    return (surfacePos.xz - region.zw) * region.xy + vec2(0.5, 0.5);
}

float hbgWaterLargeCurrentAngle(vec3 surfacePos, float groupOrientation, float baseAngle)
{
    if (u_waterLargeCurrentParams.y <= 0.5 || u_waterLargeCurrentParams.x <= 1.0e-4) {
        return baseAngle;
    }
    const vec2 uv = hbgWaterCurrentUV(surfacePos, u_waterLargeCurrent, u_waterLargeCurrentParams.z);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return baseAngle;
    }
    const vec3 encoded = texture2D(s_waterLargeCurrentTexture, uv).xyz;
    return hbgWaterCurrentAngleFromMap(encoded, groupOrientation, baseAngle, u_waterLargeCurrentParams.x);
}

float hbgWaterRipplesCurrentAngle(vec3 surfacePos, float groupOrientation, float baseAngle)
{
    if (u_waterRipplesCurrentParams.y <= 0.5 || u_waterRipplesCurrentParams.x <= 1.0e-4) {
        return baseAngle;
    }
    const vec2 uv = hbgWaterCurrentUV(surfacePos, u_waterRipplesCurrent, u_waterRipplesCurrentParams.z);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return baseAngle;
    }
    const vec3 encoded = texture2D(s_waterRipplesCurrentTexture, uv).xyz;
    return hbgWaterCurrentAngleFromMap(encoded, groupOrientation, baseAngle, u_waterRipplesCurrentParams.x);
}

float hbgWaterBandFade(vec3 surfacePos, float start, float distance)
{
    if (distance <= 1.0e-3) {
        return 1.0;
    }
    const float cameraDistance = length(surfacePos.xz - u_global_cameraPos.xz);
    return 1.0 - smoothstep(max(start, 0.0), max(start + distance, start + 1.0e-3), cameraDistance);
}

vec3 hbgWaterWaveNormalScaled(vec3 surfacePos, bool cameraUnderWater, float phaseScale)
{
    const float strength = clamp(u_waterSurfaceWave.z, 0.0, 4.0);
    const vec3 flatNormal = cameraUnderWater ? vec3(0.0, -1.0, 0.0) : vec3(0.0, 1.0, 0.0);
    if (strength <= 1.0e-4)
    {
        return flatNormal;
    }

    // HDRP evaluates water normals from the simulation; this v1 uses two
    // deterministic wave gradients as the low-frequency normal approximation.
    const float scale = hbgWaterBandScale();
    const float t = u_global_time.x * max(u_waterSurfaceWave.y, 0.0);
    const vec2 p = surfacePos.xz * scale * max(phaseScale, 1.0e-4);
    const vec3 waterMask = hbgWaterMask(surfacePos);
    vec2 gradient;
    if (u_waterSurfaceWave.w > 1.5)
    {
        // HDRP Pool has one ripples-only band (k_RipplesBandSize=10m); the
        // Pool preset also uses timeMultiplier 0.8. Use a single directional
        // ripple gradient instead of the two-band Ocean/River approximation.
        const vec2 rippleP = surfacePos.xz * (1.0 / 10.0) * max(phaseScale, 1.0e-4);
        const float rippleT = t * 0.8;
        const float rippleChaosAngle =
            hbgWaterChaosAngle(0.0, hbgWaterRipplesChaos(), rippleP, 1.7);
        const vec2 rippleDirection = vec2(cos(rippleChaosAngle), sin(rippleChaosAngle));
        const vec2 ripplePerpendicular = vec2(-rippleDirection.y, rippleDirection.x);
        const vec2 rippleLocal =
            vec2(dot(rippleP, rippleDirection), dot(rippleP, ripplePerpendicular));
        gradient = vec2(cos(rippleLocal.x * 3.1 + rippleLocal.y * 1.7 + rippleT * 1.1),
                        cos(rippleLocal.x * 1.9 - rippleLocal.y * 3.3 - rippleT * 0.9)) * 0.5;
        gradient *= waterMask.xy * hbgWaterRipplesWindAmplitude();
    }
    else if (u_waterSurfaceWave.w > 0.5)
    {
        // HDRP River evaluates two bands: the large band uses repetitionSize
        // (the River preset uses 75m) and band 1 uses k_RipplesBandSize=10m.
        // Use separate mask channels for the two bands. The legacy path keeps
        // one currentSpeed/currentDirection pair; a current map adds per-band
        // direction and phase advection with independent speeds.
        const vec2 currentDirection = vec2(u_waterSurfaceColor.w, u_waterCaustics.w);
        const float currentLength = length(currentDirection);
        const vec2 flowDirection =
            currentLength > 1.0e-6 ? currentDirection / currentLength : vec2(1.0, 0.0);
        const vec2 legacyFlowOffset = flowDirection * max(u_waterSurfaceRefraction.w, 0.0) * t;
        const vec2 legacyLargeP =
            (surfacePos.xz - legacyFlowOffset) * scale * max(phaseScale, 1.0e-4);
        const vec2 legacyRippleP =
            (surfacePos.xz - legacyFlowOffset) * (1.0 / 10.0) * max(phaseScale, 1.0e-4);
        const float rippleT = t * 1.6;
        // HDRP patchOrientation rotates each band. u_waterParams.w carries
        // largeOrientation and u_waterFoamColor.w carries the effective
        // ripplesOrientation (inherited from large on CPU when requested).
        const float largeBaseAngle =
            hbgWaterChaosAngle(u_waterParams.w, hbgWaterLargeChaos(), legacyLargeP, 0.0);
        const float largeChaosAngle =
            hbgWaterLargeCurrentAngle(surfacePos, u_waterParams.w, largeBaseAngle);
        const float rippleBaseAngle =
            hbgWaterChaosAngle(u_waterFoamColor.w, hbgWaterRipplesChaos(), legacyRippleP, 1.7);
        const float rippleChaosAngle =
            hbgWaterRipplesCurrentAngle(surfacePos, u_waterFoamColor.w, rippleBaseAngle);
        const bool largeMapActive = u_waterLargeCurrentParams.y > 0.5;
        const bool ripplesMapActive = u_waterRipplesCurrentParams.y > 0.5;
        const vec2 largeFlowDirection =
            largeMapActive ? vec2(cos(largeChaosAngle), sin(largeChaosAngle)) : flowDirection;
        const vec2 rippleFlowDirection =
            ripplesMapActive ? vec2(cos(rippleChaosAngle), sin(rippleChaosAngle)) : flowDirection;
        const vec2 largeFlowOffset =
            largeFlowDirection * max(u_waterCurrent.x, 0.0) * t;
        const vec2 rippleFlowOffset =
            rippleFlowDirection * max(u_waterCurrent.y, 0.0) * t;
        const vec2 largeP =
            (surfacePos.xz - largeFlowOffset) * scale * max(phaseScale, 1.0e-4);
        const vec2 rippleP =
            (surfacePos.xz - rippleFlowOffset) * (1.0 / 10.0) * max(phaseScale, 1.0e-4);
        const vec2 largeDirection = vec2(cos(largeChaosAngle), sin(largeChaosAngle));
        const vec2 largePerpendicular = vec2(-largeDirection.y, largeDirection.x);
        const vec2 rippleDirection = vec2(cos(rippleChaosAngle), sin(rippleChaosAngle));
        const vec2 ripplePerpendicular = vec2(-rippleDirection.y, rippleDirection.x);
        const vec2 largeLocal = vec2(dot(largeP, largeDirection), dot(largeP, largePerpendicular));
        const vec2 rippleLocal = vec2(dot(rippleP, rippleDirection), dot(rippleP, ripplePerpendicular));
        const vec2 largeLocalGradient =
            vec2(cos(largeLocal.x * 1.7 + t * 0.8), cos(largeLocal.y * 1.9 - t * 0.6)) * 0.65;
        const vec2 rippleLocalGradient =
            vec2(cos(rippleLocal.x * 2.9 + rippleLocal.y * 1.3 + rippleT * 1.1),
                 cos(rippleLocal.y * 3.1 - rippleLocal.x * 1.7 - rippleT * 0.9)) * 0.35 *
            hbgWaterRipplesWindAmplitude();
        const vec2 largeGradient =
            largeDirection * largeLocalGradient.x + largePerpendicular * largeLocalGradient.y;
        const vec2 rippleGradient =
            rippleDirection * rippleLocalGradient.x + ripplePerpendicular * rippleLocalGradient.y;
        // HDRP EvaluateBandCount(River) is two bands when ripples are enabled
        // and one large band otherwise. u_waterParams.z carries the toggle.
        gradient = largeGradient * waterMask.x * hbgWaterLargeWindAmplitude();
        if (u_waterParams.z > 0.5)
        {
            gradient += rippleGradient * waterMask.y;
        }
    }
    else
    {
        const float largeBaseAngle =
            hbgWaterChaosAngle(0.0, hbgWaterLargeChaos(), p, 0.0);
        const float largeChaosAngle = hbgWaterLargeCurrentAngle(surfacePos, 0.0, largeBaseAngle);
        const float rippleBaseAngle =
            hbgWaterChaosAngle(0.0, hbgWaterRipplesChaos(), p, 1.7);
        const float rippleChaosAngle = hbgWaterRipplesCurrentAngle(surfacePos, 0.0, rippleBaseAngle);
        const bool largeMapActive = u_waterLargeCurrentParams.y > 0.5;
        const bool ripplesMapActive = u_waterRipplesCurrentParams.y > 0.5;
        const vec2 largeFlowOffset =
            (largeMapActive ? vec2(cos(largeChaosAngle), sin(largeChaosAngle)) : vec2(0.0, 0.0)) *
            max(u_waterCurrent.x, 0.0) * t;
        const vec2 rippleFlowOffset =
            (ripplesMapActive ? vec2(cos(rippleChaosAngle), sin(rippleChaosAngle)) : vec2(0.0, 0.0)) *
            max(u_waterCurrent.y, 0.0) * t;
        const vec2 largeP =
            (surfacePos.xz - largeFlowOffset) * scale * max(phaseScale, 1.0e-4);
        const vec2 rippleP =
            (surfacePos.xz - rippleFlowOffset) * scale * max(phaseScale, 1.0e-4);
        const vec2 largeDirection = vec2(cos(largeChaosAngle), sin(largeChaosAngle));
        const vec2 largePerpendicular = vec2(-largeDirection.y, largeDirection.x);
        const vec2 rippleDirection = vec2(cos(rippleChaosAngle), sin(rippleChaosAngle));
        const vec2 ripplePerpendicular = vec2(-rippleDirection.y, rippleDirection.x);
        const vec2 largeLocal = vec2(dot(largeP, largeDirection), dot(largeP, largePerpendicular));
        const vec2 rippleLocal = vec2(dot(rippleP, rippleDirection), dot(rippleP, ripplePerpendicular));
        if (u_waterBands.y > 0.5)
        {
            // HDRP Ocean defaults to three bands: band0/band1 are large swells
            // with the same orientation and wind speed but different patch
            // sizes, band2 is the 10m ripple band. Keep this opt-in so stock
            // assets retain the historical two-component output.
            const float band1Ratio = max(u_waterBands.z, 1.0);
            const vec2 large1P =
                (surfacePos.xz - largeFlowOffset) * scale * band1Ratio * max(phaseScale, 1.0e-4);
            const float large1BaseAngle =
                hbgWaterChaosAngle(u_waterParams.w, hbgWaterLargeChaos(), large1P, 0.7);
            const float large1Angle =
                hbgWaterLargeCurrentAngle(surfacePos, u_waterParams.w, large1BaseAngle);
            const vec2 large1Direction = vec2(cos(large1Angle), sin(large1Angle));
            const vec2 large1Perpendicular = vec2(-large1Direction.y, large1Direction.x);
            const vec2 large1Local =
                vec2(dot(large1P, large1Direction), dot(large1P, large1Perpendicular));
            const float large0 =
                cos(largeLocal.x * 1.7 + t * 1.3) * 0.6 + cos(largeLocal.y * 2.9 - t * 0.7) * 0.4;
            const float large1 =
                cos(large1Local.x * 2.3 + t * 1.1) * 0.6 + cos(large1Local.y * 2.7 - t * 0.9) * 0.4;
            const vec2 rippleP3 =
                (surfacePos.xz - rippleFlowOffset) * (1.0 / 10.0) * max(phaseScale, 1.0e-4);
            const float rippleBase3 =
                hbgWaterChaosAngle(0.0, hbgWaterRipplesChaos(), rippleP3, 1.7);
            const float rippleAngle3 =
                hbgWaterRipplesCurrentAngle(surfacePos, 0.0, rippleBase3);
            const vec2 rippleDirection3 = vec2(cos(rippleAngle3), sin(rippleAngle3));
            const vec2 ripplePerpendicular3 = vec2(-rippleDirection3.y, rippleDirection3.x);
            const vec2 rippleLocal3 =
                vec2(dot(rippleP3, rippleDirection3), dot(rippleP3, ripplePerpendicular3));
            const float ripple3 =
                cos(rippleLocal3.y * 1.9 - t * 1.1) * 0.6 + cos(rippleLocal3.x * 3.1 + t * 0.9) * 0.4;
            const float band0Fade =
                hbgWaterBandFade(surfacePos, u_waterBandFade.x, u_waterBandFade.y);
            const float band1Fade =
                hbgWaterBandFade(surfacePos, u_waterBandFade.z, u_waterBandFade.w);
            const float rippleFade =
                hbgWaterBandFade(surfacePos, u_waterBandFade2.x, u_waterBandFade2.y);
            gradient = vec2(
                (large0 * band0Fade + large1 * band1Fade * max(u_waterBands.x, 0.0)) *
                    waterMask.x * hbgWaterLargeWindAmplitude(),
                ripple3 * rippleFade * waterMask.y * hbgWaterRipplesWindAmplitude());
            if (u_waterParams.z <= 0.5)
            {
                gradient.y = 0.0;
            }
        }
        else
        {
            gradient = vec2(
                (cos(largeLocal.x * 1.7 + t * 1.3) * 0.6 + cos(largeLocal.y * 2.9 - t * 0.7) * 0.4) *
                    waterMask.x * hbgWaterLargeWindAmplitude(),
                (cos(rippleLocal.y * 1.9 - t * 1.1) * 0.6 + cos(rippleLocal.x * 3.1 + t * 0.9) * 0.4) *
                    waterMask.y * hbgWaterRipplesWindAmplitude());
            if (u_waterParams.z <= 0.5)
            {
                gradient.y = 0.0;
            }
        }
    }
    vec3 normal = normalize(vec3(-gradient.x * strength, 1.0, -gradient.y * strength));
    if (cameraUnderWater)
    {
        normal.y = -normal.y;
    }
    return normal;
}

vec3 hbgWaterWaveNormal(vec3 surfacePos, bool cameraUnderWater)
{
    return hbgWaterWaveNormalScaled(surfacePos, cameraUnderWater, 1.0);
}

// HDRP WaterCaustics.shader evaluates the ratio between the water grid area and
// the area after refraction. This v1 computes the same Jacobian from the
// procedural wave normal's horizontal displacement; a flat surface has a
// determinant of one and therefore no caustic modulation.
float hbgWaterJacobian(vec3 surfacePos, float tiling, float virtualDepth)
{
    const float tilingScale = max(tiling, 1.0e-4);
    const float eps = hbgWaterBandScale() * 0.02 / tilingScale;
    virtualDepth = max(virtualDepth, 0.05);
    const vec3 normal = hbgWaterWaveNormalScaled(surfacePos, false, tilingScale);
    const vec3 normalX = hbgWaterWaveNormalScaled(surfacePos + vec3(eps, 0.0, 0.0), false, tilingScale);
    const vec3 normalZ = hbgWaterWaveNormalScaled(surfacePos + vec3(0.0, 0.0, eps), false, tilingScale);
    const vec2 base = surfacePos.xz + normal.xz * virtualDepth;
    const vec2 offsetX = surfacePos.xz + vec2(eps, 0.0) + normalX.xz * virtualDepth;
    const vec2 offsetZ = surfacePos.xz + vec2(0.0, eps) + normalZ.xz * virtualDepth;
    const vec2 dx = (offsetX - base) / eps;
    const vec2 dz = (offsetZ - base) / eps;
    return dx.x * dz.y - dx.y * dz.x;
}

float hbgWaterCausticFactor(vec3 surfacePos, float foam)
{
    const float weight = hbgSaturate(u_waterCaustics.y);
    if (u_waterCaustics.x <= 0.5 || weight <= 1.0e-4 || u_waterSurfaceWave.z <= 1.0e-4)
    {
        return 1.0;
    }

    const float determinant =
        hbgWaterJacobian(surfacePos, u_waterCaustics.z, max(u_waterSurfaceRefraction.y, 0.05));
    const float focus = clamp(abs(1.0 / max(abs(determinant), 1.0e-4)), 0.0, 4.0);
    return clamp(1.0 + (focus - 1.0) * weight, 0.0, 4.0) * (1.0 - hbgSaturate(foam));
}

// HDRP SampleWaterSurface.hlsl:18-20 / 543: deep foam is brighter than
// surface foam and uses a jacobian over-estimation.
#define HBG_WATER_DEEP_FOAM_JACOBIAN_OVER_ESTIMATION 1.03
#define HBG_WATER_SCATTERING_FOAM_BRIGHTNESS 2.0

// HDRP FoamUtilities.hlsl:6-100: _FoamTexture stores R=micro distance
// field, G=temporal noise, B=foam noise, A=macro distance field. The
// erosion scrolls two samples with the current direction and maps the
// reversed foam lifetime through the distance fields.
float hbgWaterFoamErosion(float foamValue, vec3 surfacePos, bool isSurfaceFoam)
{
    const float tiling = u_waterFoam2.x;
    if (tiling <= 1.0e-6)
    {
        return isSurfaceFoam ? foamValue : hbgSaturate(foamValue);
    }

    const float influence = hbgSaturate(u_waterFoam2.y);
    vec2 currentDirection = u_waterFoam2.zw;
    const float directionLength = length(currentDirection);
    currentDirection = directionLength > 1.0e-6 ? currentDirection / directionLength : vec2(1.0, 0.0);
    currentDirection *= 3.0;

    const vec2 scrollFactors = fract(u_global_time.x * 0.5 * influence + vec2(0.0, 0.5));
    const vec2 position = surfacePos.xz * tiling;
    const vec2 uvA = position - currentDirection * scrollFactors.x * tiling;
    const vec2 uvB = position - currentDirection * scrollFactors.y * tiling;
    const vec4 maskA = texture2D(s_waterFoamTexture, uvA);
    const vec4 maskB = influence > 0.0 ? texture2D(s_waterFoamTexture, uvB) : vec4(0.0, 0.0, 0.0, 0.0);
    const float blend = influence > 0.0 ? pow(cos(scrollFactors.x * 3.14159265), 2.0) : 0.0;
    const vec4 mask = mix(maskA, maskB, blend);

    const float microDistanceField = mask.r;
    const float temporalNoise = mask.g;
    const float foamNoise = hbgSaturate(mask.b);
    const float macroDistanceField = mask.a;

    float foamTime = hbgSaturate(1.0 - foamValue);
    const float initialFoamTime = pow(foamTime, 32.0);
    const float microInfluence = mix(0.05, 0.6, foamTime);
    const float temporalInfluence = mix(0.1, 0.2, foamTime);
    const float erosion = hbgSaturate(temporalNoise * temporalInfluence + microDistanceField * microInfluence);
    foamTime = smoothstep(0.1, 0.9, hbgSaturate(foamTime - erosion));

    // HDRP FoamUtilities.hlsl:75-97: only surface foam applies the
    // sharpness/detail distance-field remap; deep foam returns only the
    // lifetime fade used by the scattering term.
    if (!isSurfaceFoam)
    {
        foamTime += initialFoamTime;
        return hbgSaturate(1.0 - foamTime);
    }

    float alpha = macroDistanceField + foamTime * (1.0 - macroDistanceField);
    alpha = hbgSaturate(alpha * mix(5.0, 0.1, foamTime));
    float detail = mix(macroDistanceField, microDistanceField, 0.5);
    detail = 1.0 - 0.45 * detail;

    foamTime += initialFoamTime;
    const float fadeOverTime = hbgSaturate(1.0 - foamTime);
    return hbgSaturate(alpha * detail * foamNoise * fadeOverTime);
}

  // HDRP SampleWaterSurface.hlsl:352-371: the simulation foam mask is
  // sampled in surface XZ using 1/extent, multiplied by the wind
  // attenuation (_SimulationFoamIntensity) and the configured offset.
  float hbgWaterFoamMask(vec3 surfacePos)
  {
      const vec2 scale = u_waterFoamMask.xy;
      const float windAttenuation = hbgSaturate(u_waterFoam.w);
      if (scale.x <= 1.0e-6 || scale.y <= 1.0e-6)
      {
          return windAttenuation;
      }
      const vec2 maskUV = surfacePos.xz * scale - u_waterFoamMask.zw * scale + vec2(0.5, 0.5);
      return texture2D(s_waterFoamMaskTexture, maskUV).r * windAttenuation;
  }

  // HDRP SampleWaterSurface.hlsl:357-359: foam appears where the water
  // simulation Jacobian is compressed: saturate(-jacobian + foamAmount).
  // SampleWaterSurface.hlsl:542-543 derives both the surface foam and the
  // scattering deep foam from the same simulation, with deep foam using a
  // 1.03 jacobian over-estimation and scattering brightness 2.
  vec2 hbgWaterFoam(vec3 surfacePos)
  {
      if (u_waterFoam.x <= 0.5 || u_waterFoam.y <= 1.0e-4 || u_waterSurfaceWave.z <= 1.0e-4)
      {
          return vec2(0.0, 0.0);
      }
      const float determinant = hbgWaterJacobian(surfacePos, 1.0, 0.5);
      const float foamAmount = hbgSaturate(u_waterFoam.y);
      const float foamMask = hbgWaterFoamMask(surfacePos);
      const float surfaceFoam = hbgSaturate(-determinant + foamAmount) * foamMask;
      const float deepFoam =
          HBG_WATER_SCATTERING_FOAM_BRIGHTNESS * foamMask *
          hbgSaturate(-determinant + hbgSaturate(foamAmount * HBG_WATER_DEEP_FOAM_JACOBIAN_OVER_ESTIMATION));
      return vec2(hbgWaterFoamErosion(surfaceFoam, surfacePos, true),
                  hbgWaterFoamErosion(deepFoam, surfacePos, false));
  }

bool hbgWaterProjectUv(vec3 worldPosition, out vec2 uv)
{
    const vec4 clip = mul(u_global_viewProj, vec4(worldPosition, 1.0));
    if (clip.w <= 1.0e-6)
    {
        uv = vec2(0.0, 0.0);
        return false;
    }
    const vec2 ndc = clip.xy / clip.w;
    uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    return uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0;
}

// HDRP WaterUtilities.hlsl:137-218: above-water low-frequency refraction walks
// along the perturbed surface normal, samples the background, and rejects
// samples that are in front of the water surface.
vec3 hbgWaterRefractedSource(vec3 cameraPos, vec3 surfacePos, vec3 rayEnd, bool sky,
                             vec3 normal, out float refractedPath, out bool valid)
{
    refractedPath = 0.0;
    valid = false;
    const float weight = hbgSaturate(u_waterSurfaceRefraction.x);
    const vec2 horizontal = normal.xz;
    if (weight <= 1.0e-4 || dot(horizontal, horizontal) <= 1.0e-8)
    {
        return vec3(0.0, 0.0, 0.0);
    }

    const vec3 viewToCamera = normalize(cameraPos - surfacePos);
    const float backgroundDistance = sky ? 1.0e4 : length(rayEnd - surfacePos);
    const float refractionDistance = min(backgroundDistance, max(u_waterSurfaceRefraction.y, 0.0));
    // HDRP WaterUtilities.hlsl:157-166: (waterNormal * (1 - up)) keeps the
    // low-frequency normal's horizontal magnitude instead of renormalizing.
    const vec3 refractedView = vec3(horizontal.x, 0.0, horizontal.y);
    vec2 distortedUv = vec2(0.0, 0.0);
    if (!hbgWaterProjectUv(surfacePos + refractedView * refractionDistance, distortedUv))
    {
        return vec3(0.0, 0.0, 0.0);
    }
    distortedUv = clamp(distortedUv, vec2(0.0, 0.0), vec2(1.0, 1.0));

    const float hitDepth = texture2D(s_refractionSourceDepth, distortedUv).r;
    const bool hitSky = hitDepth >= 0.999999;
    const vec3 hitPosition = hbgWaterWorldPosition(distortedUv, hitSky ? 1.0 : hitDepth);
    if (!hitSky && dot(hitPosition - surfacePos, viewToCamera) > 0.0)
    {
        return vec3(0.0, 0.0, 0.0);
    }

    refractedPath = hitSky ? 1.0e4 : length(hitPosition - surfacePos);
    valid = true;
    return texture2D(s_bakedIndirect, distortedUv).rgb;
}

// HDRP Water.hlsl:759-782 routes the back-face (underwater) case through the
// same ComputeWaterRefractionParams path; this v1 traces the refracted ray out
// of the water volume and samples the above-water scene, with TIR falling back
// to the analytic surface reflection.
vec3 hbgWaterUnderwaterRefractedSource(vec3 cameraPos, vec3 surfacePos, vec3 rayEnd, bool sky,
                                       vec3 normal, out bool valid)
{
    valid = false;
    const float weight = hbgSaturate(u_waterSurfaceRefraction.x);
    if (weight <= 1.0e-4)
    {
        return vec3(0.0, 0.0, 0.0);
    }

    const vec3 waterNormal = normalize(vec3(normal.x, -abs(normal.y), normal.z));
    const vec3 incident = normalize(surfacePos - cameraPos);
    const vec3 refracted = refract(incident, waterNormal, 1.3333333);
    if (dot(refracted, refracted) <= 1.0e-8)
    {
        return vec3(0.0, 0.0, 0.0);
    }

    const float backgroundDistance = sky ? 1.0e4 : length(rayEnd - surfacePos);
    const float refractionDistance = min(backgroundDistance, max(u_waterSurfaceRefraction.y, 0.0));
    vec2 distortedUv = vec2(0.0, 0.0);
    if (!hbgWaterProjectUv(surfacePos + refracted * refractionDistance, distortedUv))
    {
        return vec3(0.0, 0.0, 0.0);
    }
    distortedUv = clamp(distortedUv, vec2(0.0, 0.0), vec2(1.0, 1.0));

    const float hitDepth = texture2D(s_refractionSourceDepth, distortedUv).r;
    const bool hitSky = hitDepth >= 0.999999;
    if (!hitSky)
    {
        const vec3 hitPosition = hbgWaterWorldPosition(distortedUv, hitDepth);
        if (hitPosition.y < u_waterParams.x)
        {
            return vec3(0.0, 0.0, 0.0);
        }
    }

    valid = true;
    return texture2D(s_bakedIndirect, distortedUv).rgb;
}

vec3 hbgWaterSurfaceColor(vec3 cameraPos, vec3 surfacePos, bool cameraUnderWater, vec3 normal, float foam)
{
    const vec3 incident = normalize(surfacePos - cameraPos);
    const float nDotV = hbgSaturate(dot(normal, -incident));
    const float fresnel = 0.02 + 0.98 * pow(1.0 - nDotV, 5.0);
    const vec3 reflectionDirection = reflect(incident, normal);
    // HDRP Water.hlsl:394-407 EvaluateSmoothnessFade: once the surface is
    // smoother than roughnessEndValue, fade perceptual roughness toward it with
    // camera distance.
    float roughness = 1.0 - hbgSaturate(u_waterSurface.y);
    const float roughnessEndValue = 1.0 - hbgSaturate(u_waterSurfaceFade.x);
    if (roughness < roughnessEndValue)
    {
        const float distanceToCamera = length(surfacePos - cameraPos);
        const float fadeDistance = max(u_waterSurfaceFade.z, 1.0e-4);
        const float blendValue = hbgSaturate((distanceToCamera - u_waterSurfaceFade.y) / fadeDistance);
        roughness = mix(roughness, roughnessEndValue, blendValue);
    }
    // HDRP WaterUtilities.hlsl:83-90 blends water smoothness toward
    // _WaterFoamSmoothness as the foam value rises.
    const float foamValue = hbgSaturate(foam);
    roughness = mix(roughness, 1.0 - hbgSaturate(u_waterFoam.z), foamValue);
    // HDRP Water.hlsl:427 uses max(profile.envPerceptualRoughness,
    // bsdfData.perceptualRoughness) for IBL. envPerceptualRoughness is derived
    // from largeWindSpeed in WaterSystem.FillWaterSurfaceProfile.
    const float iblPerceptualRoughness = max(hbgSaturate(u_waterSurfaceFade.w), roughness);
    const vec3 bodyColor = u_waterSurfaceColor.rgb;
    const vec3 foamColor = u_waterFoamColor.rgb * foamValue;
    // HDRP water materials consume the regular reflection hierarchy. Sample it at
    // the water surface point, not at the camera, so box/sphere probe proxies and
    // their influence weights match the reflected world position.
    float probeWeight = 0.0;
    vec3 reflection =
        hbgSampleProbeReflection(surfacePos, reflectionDirection, iblPerceptualRoughness, probeWeight);
    float reflectionCoverage = probeWeight;
    const float skyWeight = u_environment_skyParams.w;
    if (skyWeight > 0.5)
    {
        reflection += hbgSampleEnvironment(reflectionDirection, iblPerceptualRoughness) * (1.0 - reflectionCoverage);
        reflectionCoverage = 1.0;
    }
    if (reflectionCoverage < 1.0)
    {
        reflection += bodyColor * (1.0 - reflectionCoverage);
    }

    const float reflectionWeight = fresnel * hbgSaturate(u_waterSurface.w);
    return mix(bodyColor, reflection, reflectionWeight) + foamColor * (1.0 - reflectionWeight);
}

void main()
{
    const float mode = u_bakedGICompositeMode.x;
    const vec2 screenSize = u_global_screenSize.xy;
    const vec2 invScreen = u_global_screenSize.zw;
    const vec2 sourceSize = max(u_bakedGICompositeMode.yz, vec2(1.0, 1.0));

    if (mode > 6.5)
    {
        const vec2 uv = gl_FragCoord.xy * invScreen;
        vec3 sourceColor = texture2D(s_bakedIndirect, uv).rgb;
        const float rawDepth = texture2D(s_refractionSourceDepth, uv).r;
        const vec3 cameraPos = u_global_cameraPos.xyz;
        const bool cameraUnderWater = cameraPos.y < u_waterParams.x;
        const bool sky = rawDepth >= 0.999999;
        const vec3 rayEnd = hbgWaterWorldPosition(uv, sky ? 1.0 : rawDepth);

        float pathLength = 0.0;
        if (sky)
        {
            pathLength = cameraUnderWater ? 1.0e6 : 0.0;
        }
        else
        {
            pathLength = hbgWaterPathLength(cameraPos, rayEnd, u_waterParams.x);
        }

        bool surfaceVisible = false;
        float surfaceT = 0.0;
        float refractedPath = 0.0;
        vec3 surfacePos = cameraPos;
        vec3 surfaceNormal = cameraUnderWater ? vec3(0.0, -1.0, 0.0) : vec3(0.0, 1.0, 0.0);
        vec3 underwaterRefractedColor = vec3(0.0, 0.0, 0.0);
        float underwaterRefractionWeight = 0.0;
        vec2 surfaceFoam = vec2(0.0, 0.0);
        if (u_waterSurface.x > 0.5)
        {
            surfaceT = hbgWaterSurfaceDistance(cameraPos, rayEnd, u_waterParams.x, surfaceVisible);
            if (surfaceVisible)
            {
                surfacePos = mix(cameraPos, rayEnd, surfaceT);
                surfaceNormal = hbgWaterWaveNormal(surfacePos, cameraUnderWater);
                // HDRP SampleWaterSurface.hlsl:560 evaluates deep foam before
                // shading; the same deep foam feeds the scattering term for
                // above-water and underwater surface hits. SampleWaterSurface
                // surface foam is only shaded on the above-water side.
                surfaceFoam = hbgWaterFoam(surfacePos);
                if (!cameraUnderWater && !sky && u_waterSurfaceRefraction.x > 0.0)
                {
                    bool valid = false;
                    const vec3 refracted = hbgWaterRefractedSource(cameraPos, surfacePos, rayEnd, sky,
                                                                   surfaceNormal, refractedPath, valid);
                    if (valid)
                    {
                        const float weight = hbgSaturate(u_waterSurfaceRefraction.x);
                        sourceColor = mix(sourceColor, refracted, weight);
                        pathLength = mix(pathLength, refractedPath, weight);
                    }
                }
                else if (cameraUnderWater && u_waterSurfaceRefraction.x > 0.0)
                {
                    bool valid = false;
                    const vec3 refracted =
                        hbgWaterUnderwaterRefractedSource(cameraPos, surfacePos, rayEnd, sky,
                                                          surfaceNormal, valid);
                    if (valid)
                    {
                        underwaterRefractedColor = refracted;
                        underwaterRefractionWeight = hbgSaturate(u_waterSurfaceRefraction.x);
                    }
                }
            }
            if (surfaceVisible && !cameraUnderWater && !sky && u_waterCaustics.x > 0.5)
            {
                sourceColor *= hbgWaterCausticFactor(surfacePos, surfaceFoam.x);
            }
            if (surfaceVisible && sky)
            {
                // The sky is above the water surface; the surface, not the
                // infinite water volume, owns the remaining path. Underwater,
                // keep the camera-to-surface absorption for the Snell window.
                pathLength = cameraUnderWater && u_waterSurfaceRefraction.x > 0.0
                                 ? length(surfacePos - cameraPos)
                                 : 0.0;
            }
        }

        const vec3 extinction = u_waterExtinction.xyz * (1.0 / max(u_waterParams.y, 1.0e-3));
        const vec3 transmittance = exp(-extinction * pathLength);
        // HDRP WaterUtilities.hlsl:234-246: deep foam brightens the water
        // scattering term, not the surface foam color.
        const float deepFoam = surfaceVisible ? surfaceFoam.y : 0.0;
        vec3 color = sourceColor * transmittance +
                     u_waterScattering.rgb * (1.0 + deepFoam) * (1.0 - transmittance);
        if (surfaceVisible)
        {
            const float surfaceFoamColor = cameraUnderWater ? 0.0 : surfaceFoam.x;
            vec3 surfaceColor = hbgWaterSurfaceColor(cameraPos, surfacePos, cameraUnderWater, surfaceNormal,
                                                     surfaceFoamColor);
            if (underwaterRefractionWeight > 0.0)
            {
                surfaceColor =
                    mix(surfaceColor, underwaterRefractedColor, underwaterRefractionWeight);
            }
            color = mix(color, surfaceColor, hbgSaturate(u_waterSurface.z));
        }
        gl_FragColor = vec4(color, 1.0);
        return;
    }

    if (mode > 5.5)
    {
        const vec2 texel = vec2(1.0, 1.0) / sourceSize;
        const vec2 uv = gl_FragCoord.xy / sourceSize;
        const vec2 axis = u_bakedGICompositeMode.w > 0.5 ? vec2(0.0, texel.y) : vec2(texel.x, 0.0);
        const float w0 = hbgColorPyramidGaussianWeight(0.0);
        const float w1 = hbgColorPyramidGaussianWeight(1.0);
        const float w2 = hbgColorPyramidGaussianWeight(2.0);
        const float w3 = hbgColorPyramidGaussianWeight(3.0);
        const float w4 = hbgColorPyramidGaussianWeight(4.0);
        const vec2 offset1 = axis * (1.0 + (w2 / (w1 + w2)));
        const vec2 offset2 = axis * (3.0 + (w4 / (w3 + w4)));
        const vec2 uvM2 = clamp(uv - offset2, vec2(0.0, 0.0), vec2(1.0, 1.0));
        const vec2 uvM1 = clamp(uv - offset1, vec2(0.0, 0.0), vec2(1.0, 1.0));
        const vec2 uvP1 = clamp(uv + offset1, vec2(0.0, 0.0), vec2(1.0, 1.0));
        const vec2 uvP2 = clamp(uv + offset2, vec2(0.0, 0.0), vec2(1.0, 1.0));
        gl_FragColor =
            texture2DLod(s_bakedIndirect, uvM2, 0.0) * (w3 + w4) +
            texture2DLod(s_bakedIndirect, uvM1, 0.0) * (w1 + w2) +
            texture2DLod(s_bakedIndirect, uv, 0.0) * w0 +
            texture2DLod(s_bakedIndirect, uvP1, 0.0) * (w1 + w2) +
            texture2DLod(s_bakedIndirect, uvP2, 0.0) * (w3 + w4);
        return;
    }

    if (mode > 4.5)
    {
        const vec2 targetSize = max(floor(sourceSize * 0.5), vec2(1.0, 1.0));
        const vec2 uv = gl_FragCoord.xy / targetSize;
        const vec2 texel = vec2(0.5, 0.5) / sourceSize;
        gl_FragColor = (texture2DLod(s_bakedIndirect, uv + vec2(-texel.x, -texel.y), 0.0) +
                        texture2DLod(s_bakedIndirect, uv + vec2(texel.x, -texel.y), 0.0) +
                        texture2DLod(s_bakedIndirect, uv + vec2(-texel.x, texel.y), 0.0) +
                        texture2DLod(s_bakedIndirect, uv + vec2(texel.x, texel.y), 0.0)) * 0.25;
        return;
    }

    if (mode > 3.5)
    {
        const vec2 uv = gl_FragCoord.xy * invScreen;
        const vec4 encoded = texture2DLod(s_distortionMap, uv, 0.0);
        vec2 offset = encoded.xy;
        const vec2 target = gl_FragCoord.xy + offset;
        if (target.x < 0.0 || target.y < 0.0 || target.x >= screenSize.x || target.y >= screenSize.y)
        {
            offset = vec2(0.0, 0.0);
        }
        else if (texture2DLod(s_distortionMap, target * invScreen, 0.0).b <= 0.0)
        {
            offset = vec2(0.0, 0.0);
        }

        const vec2 distortedUv = (gl_FragCoord.xy + offset * 0.9) * invScreen;
        if (u_bakedGICompositeMode.z > 0.5)
        {
            const float maxMip = max(u_bakedGICompositeMode.y, 0.0);
            const float mip = maxMip * hbgSaturate(encoded.a);
            const float mipCeiled = ceil(mip);
            const vec2 mipSize = max(floor(screenSize / exp2(mipCeiled)), vec2(1.0, 1.0));
            vec2 maxCoord = min(mipSize * exp2(mipCeiled) * invScreen, vec2(1.0, 1.0));
            maxCoord -= vec2(0.5, 0.5) / mipSize;
            gl_FragColor = texture2DLod(s_bakedIndirect, min(distortedUv, maxCoord), mip);
        }
        else
        {
            gl_FragColor = texture2DLod(s_bakedIndirect, distortedUv, 0.0);
        }
        return;
    }

    const bool copySource = mode > 1.5;
    const bool combineSource = mode > 2.5;
    const vec2 uv = copySource ? gl_FragCoord.xy * invScreen
                               : vec2(v_texcoord0.x, 1.0 - v_texcoord0.y);
    const vec4 baked = texture2D(s_bakedIndirect, uv);
    const vec4 preColor = texture2D(s_refractionPreColor, uv);
    const float sourceDepth = texture2D(s_refractionSourceDepth, uv).r;

    vec3 rgb = baked.rgb;
    float alpha = u_bakedGICompositeMode.x < 0.5 ? 0.0 : baked.a;
    if (copySource)
    {
        alpha = u_bakedGICompositeMode.y > 0.5 ? sourceDepth : 1.0;
        if (combineSource)
        {
            rgb = preColor.rgb + baked.rgb * (1.0 - preColor.a);
        }
    }
    gl_FragColor = vec4(rgb, alpha);
}
