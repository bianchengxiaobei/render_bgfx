#ifndef HBG_REFRACTION_SC
#define HBG_REFRACTION_SC

#include "common/common.sc"

float hbgRefractionFeature(float features)
{
    return mod(floor(features / 2.0), 2.0);
}

// ScreenSpaceTracing.hlsl:52 ScreenSpaceProxyRaycastRefraction. HDRP intersects
// the refracted view ray against the reflection-probe proxy volume and projects
// the exit point back to screen space. Reflection proxy volumes are Box or
// Sphere; when no probe is selected, LightLoopDef.hlsl:119-129 uses the sky
// proxy sphere centered on the camera with the renderer extents as radius.
bool hbgRefractionProxyRaycast(vec3 rayOriginWS, vec3 rayDirectionWS, out vec2 hitUV)
{
    hitUV = vec2(0.0, 0.0);

    mat4 worldToProbe = u_probe_worldToProbe0;
    vec4 probeExtents = u_probe_extents0;
    float probeEnabled = u_probe_params0.x;
    float proxyShape = u_probe_params0.w;
    if (probeEnabled < 0.5)
    {
        worldToProbe = u_probe_worldToProbe1;
        probeExtents = u_probe_extents1;
        probeEnabled = u_probe_params1.x;
        proxyShape = u_probe_params1.w;
    }
    if (probeEnabled < 0.5)
    {
        worldToProbe = u_probe_worldToProbe2;
        probeExtents = u_probe_extents2;
        probeEnabled = u_probe_params2.x;
        proxyShape = u_probe_params2.w;
    }
    if (probeEnabled < 0.5)
    {
        worldToProbe = u_probe_worldToProbe3;
        probeExtents = u_probe_extents3;
        probeEnabled = u_probe_params3.x;
        proxyShape = u_probe_params3.w;
    }

    vec3 localOrigin = vec3(0.0, 0.0, 0.0);
    vec3 localDirection = rayDirectionWS;
    vec3 extents = vec3(1.0, 1.0, 1.0);
    float proxyRadius = 0.0;
    if (probeEnabled >= 0.5)
    {
        extents = max(abs(probeExtents.xyz), vec3(1.0e-4, 1.0e-4, 1.0e-4));
        localOrigin = mul(worldToProbe, vec4(rayOriginWS, 1.0)).xyz;
        localDirection = mul(worldToProbe, vec4(rayDirectionWS, 0.0)).xyz;
        proxyRadius = extents.x;
    }
    else
    {
        // LightLoopDef.hlsl:119-129 InitDefaultRefractionEnvLightData: the
        // sky proxy is centered on the camera (proxyPositionRWS = 0).
        if (u_probe_global.z < 0.5 || u_probe_global.w <= 0.0)
        {
            return false;
        }
        proxyShape = 1.0;
        localOrigin = rayOriginWS - u_global_cameraPos.xyz;
        proxyRadius = max(u_probe_global.w, 1.0e-4);
    }

    float projectionDistance = 0.0;
    if (proxyShape > 0.5)
    {
        // VolumeProjection.hlsl:26-37 IntersectSphereProxy and
        // GeometricTools.hlsl:107-118 IntersectRaySphereSimple.
        const float b = dot(localDirection, localOrigin) * 2.0;
        const float c = dot(localOrigin, localOrigin) - proxyRadius * proxyRadius;
        const float discriminant = b * b - 4.0 * c;
        if (discriminant < 0.0)
        {
            return false;
        }
        projectionDistance = abs(sqrt(discriminant) - b) * 0.5;
    }
    else
    {
        // VolumeProjection.hlsl:39-45 / GeometricTools.hlsl:81-93
        // IntersectBoxProxy / IntersectRayAABBSimple.
        vec3 safeDirection = localDirection;
        safeDirection.x =
            abs(safeDirection.x) < 1.0e-6 ? (safeDirection.x < 0.0 ? -1.0e-6 : 1.0e-6) : safeDirection.x;
        safeDirection.y =
            abs(safeDirection.y) < 1.0e-6 ? (safeDirection.y < 0.0 ? -1.0e-6 : 1.0e-6) : safeDirection.y;
        safeDirection.z =
            abs(safeDirection.z) < 1.0e-6 ? (safeDirection.z < 0.0 ? -1.0e-6 : 1.0e-6) : safeDirection.z;

        const vec3 inverseDirection = 1.0 / safeDirection;
        const vec3 t0 = (-extents - localOrigin) * inverseDirection;
        const vec3 t1 = (extents - localOrigin) * inverseDirection;
        const vec3 tExit = max(t0, t1);
        projectionDistance = min(min(tExit.x, tExit.y), tExit.z);
    }

    if (projectionDistance <= 1.0e-5)
    {
        return false;
    }

    const vec3 hitPositionWS = rayOriginWS + rayDirectionWS * projectionDistance;
    const vec4 hitClip = mul(u_global_viewProj, vec4(hitPositionWS, 1.0));
    if (hitClip.w <= 1.0e-4)
    {
        return false;
    }

    hitUV = hitClip.xy / hitClip.w * 0.5 + vec2(0.5, 0.5);
    return all(greaterThan(hitUV, vec2(0.0, 0.0))) && all(lessThan(hitUV, vec2(1.0, 1.0)));
}

// HDRP-style screen-space refraction. The source color is copied after opaque
// and pre-refraction draws. Rough surfaces sample the Gaussian color pyramid
// mip chain generated from the source color.
vec3 hbgApplyScreenSpaceRefraction(vec3 color, vec3 worldPos, vec3 viewWS, vec3 normalWS,
                                   vec2 screenUV, float transmission, float thickness, float ior,
                                   float enabled, float perceptualRoughness)
{
#ifdef HBG_CONTACT_SHADOW_TEXTURE
    if (enabled < 0.5 || transmission <= 0.0)
    {
        return color;
    }

    const vec3 V = normalize(viewWS);
    const vec3 N = normalize(normalWS);

    // Refraction.hlsl RefractionModelBox: planar approximation with the
    // supplied thickness and index of refraction.
    vec3 R = refract(-V, N, 1.0 / max(ior, 1.0));
    if (dot(R, R) < 1.0e-8)
    {
        R = -V;
    }

    const vec4 currentClip = mul(u_global_viewProj, vec4(worldPos, 1.0));
    const vec4 refractedClip = mul(u_global_viewProj, vec4(worldPos + R * max(thickness, 0.01), 1.0));
    if (currentClip.w <= 1.0e-4 || refractedClip.w <= 1.0e-4)
    {
        return color;
    }

    const vec2 currentNDC = currentClip.xy / currentClip.w;
    const vec2 refractedNDC = refractedClip.xy / refractedClip.w;
    vec2 offset = (refractedNDC - currentNDC) * 0.5;
    offset = clamp(offset, vec2(-0.1, -0.1), vec2(0.1, 0.1));
    vec2 sampleUV = clamp(screenUV + offset, vec2(0.0, 0.0), vec2(1.0, 1.0));

    const float proxyRaycastEnabled = step(0.5, u_pass_refractionParams.y);
    if (proxyRaycastEnabled > 0.5)
    {
        // Refraction.hlsl:51-69 RefractionModelBox. The plane exit point is the
        // ray origin for the proxy-raycast, and HDRP then traces along the
        // original view direction (-V), not along the refracted ray.
        const float exitDistance = thickness / max(dot(R, -N), 1.0e-5);
        const vec3 exitPositionWS = worldPos + R * exitDistance;
        vec2 proxyUV = vec2(0.0, 0.0);
        if (hbgRefractionProxyRaycast(exitPositionWS, -V, proxyUV))
        {
            sampleUV = proxyUV;
        }
    }

    // The source copy stores the pre-refraction linear depth in alpha. It is
    // used for the HDRP refractionOffsetMultiplier depth rejection: when the
    // offset texel is in front of the refracting surface, fall back to the
    // center texel instead of sampling an occluder through the surface.
    // colorPyramidMipCount() stops when the source max dimension drops below
    // 8, so the last valid mip is floor(log2(maxSize)) - 2.
    const float maxMip =
        max(floor(log2(max(u_global_screenSize.x, u_global_screenSize.y))) - 2.0, 0.0);
    const float roughnessEnabled = step(0.5, u_pass_refractionParams.x);
    const float mipLevel =
        roughnessEnabled * pow(hbgSaturate(perceptualRoughness), 1.3) * maxMip;

    const vec4 centerSample = texture2DLod(s_contactShadow, screenUV, 0.0);
    if (centerSample.a <= 0.0)
    {
        return color;
    }
    const vec4 offsetSample = texture2DLod(s_contactShadow, sampleUV, 0.0);
    float depthReject = 1.0;
    if (offsetSample.a < 0.999999)
    {
        vec4 sampleWorld = mul(u_global_invViewProj, vec4(sampleUV * 2.0 - 1.0, offsetSample.a, 1.0));
        sampleWorld /= max(sampleWorld.w, 1.0e-4);
        const float sampleLinear = max(-mul(u_global_view, vec4(sampleWorld.xyz, 1.0)).z, 0.0);
        const float currentLinear = max(-mul(u_global_view, vec4(worldPos, 1.0)).z, 0.0);
        depthReject = (offsetSample.a > 0.0 && sampleLinear > currentLinear + 1.0e-4) ? 1.0 : 0.0;
    }
    // HDRP Lit.hlsl: reduce the offset for rough refraction, then apply the
    // depth-rejection multiplier before sampling the color pyramid.
    const float refractionOffsetMultiplier = max(0.0, 1.0 - mipLevel * 0.08);
    const vec2 resolvedUV = mix(screenUV, sampleUV, depthReject * refractionOffsetMultiplier);

    // Fade the offset near the source border instead of introducing a hard
    // clamp seam. This is the equivalent of HDRP's EdgeOfScreenFade.
    const vec2 border = smoothstep(vec2(0.0, 0.0), vec2(0.02, 0.02), resolvedUV) *
                        smoothstep(vec2(0.0, 0.0), vec2(0.02, 0.02),
                                   vec2(1.0, 1.0) - resolvedUV);
    const float edgeWeight = border.x * border.y;

    // The refraction source owns the HDRP color-pyramid mip chain. The
    // roughness-selected mip provides the same Gaussian prefiltering as
    // HDRP's _ColorPyramidTexture without a second full-screen texture.
    const vec3 refracted = texture2DLod(s_contactShadow, resolvedUV, mipLevel).rgb;

    // Approximate HDRP's (1 - specularFGD) transmittance with a Schlick
    // Fresnel term.
    const float NdotV = hbgSaturate(abs(dot(N, V)));
    const float fresnel = pow(1.0 - NdotV, 5.0);
    const float weight = hbgSaturate(transmission) * (1.0 - fresnel) * edgeWeight;
    return mix(color, refracted, weight);
#else
    return color;
#endif
}

#endif // HBG_REFRACTION_SC
