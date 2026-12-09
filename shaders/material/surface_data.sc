#ifndef HBG_SURFACE_DATA_SC
#define HBG_SURFACE_DATA_SC

#include "common/common.sc"
#include "common/packing.sc"
#include "common/brdf.sc"
#include "material/surface_data_types.sc"
#ifdef HBG_VIRTUAL_TEXTURE
#include "material/virtual_texture.sc"
#endif

#ifdef HBG_VIRTUAL_TEXTURE
SAMPLER2DARRAY(s_baseColorMap, 0);
SAMPLER2D(s_metallicRoughnessMap, 1);
SAMPLER2DARRAY(s_normalMap, 2);
SAMPLER2D(s_occlusionMap, 3);
SAMPLER2DARRAY(s_vtPageTable, 4);
#else
SAMPLER2D(s_baseColorMap, 0);
SAMPLER2D(s_metallicRoughnessMap, 1);
SAMPLER2D(s_normalMap, 2);
SAMPLER2D(s_occlusionMap, 3);
SAMPLER2D(s_emissiveMap, 4);
#endif

SurfaceData hbgMakeSurfaceData(vec3 worldPos, vec3 geometricNormalWS, vec3 tangentWS, vec3 bitangentWS,
                               vec2 uv, float viewSign)
{
    SurfaceData surfaceData;
    surfaceData.lightLayerMask = 65535.0;

#ifdef HBG_VIRTUAL_TEXTURE
    float vtColorValid;
    vec4 baseColor = hbgVtSample(s_vtPageTable, s_baseColorMap, uv, u_virtualtexture_flags.x,
                                vtColorValid) * u_material_baseColorFactor;
#else
    vec4 baseColor = texture2D(s_baseColorMap, uv) * u_material_baseColorFactor;
#endif
    surfaceData.baseColor = baseColor.rgb;
    surfaceData.alpha = baseColor.a;

    float metallic = u_material_metallicRoughness.x;
    float roughness = u_material_metallicRoughness.y;

#ifdef HAS_MASK_MAP
    vec4 mask = texture2D(s_metallicRoughnessMap, uv);
    // glTF metallicRoughness: G = roughness, B = metallic.
    metallic *= mask.b;
    roughness *= mask.g;
    float occlusion = texture2D(s_occlusionMap, uv).r;
    float occlusionStrength = u_material_emissiveFactor.w;
    surfaceData.ambientOcclusion = mix(1.0, occlusion, occlusionStrength);
#else
    surfaceData.ambientOcclusion = 1.0;
#endif
    surfaceData.materialAmbientOcclusion = surfaceData.ambientOcclusion;

    surfaceData.metallic = hbgSaturate(metallic);
    surfaceData.perceptualRoughness = hbgSaturate(roughness);
    surfaceData.roughness = max(surfaceData.perceptualRoughness * surfaceData.perceptualRoughness, 0.001);

    vec3 normalWS = geometricNormalWS;
#ifdef HAS_NORMAL_MAP
#ifdef HBG_VIRTUAL_TEXTURE
    vec2 normalXY = vec2(0.5, 0.5);
    if (u_virtualtexture_layer.y > 1.5)
    {
        float vtNormalValid;
        normalXY = hbgVtSample(s_vtPageTable, s_normalMap, uv, u_virtualtexture_flags.y,
                               vtNormalValid).xy;
    }
    vec3 normalTS = hbgUnpackNormal(normalXY, u_material_metallicRoughness.z);
#else
    vec3 normalTS = hbgUnpackNormal(texture2D(s_normalMap, uv).xy,
                                    u_material_metallicRoughness.z);
#endif
    vec3 tangent = tangentWS;
    vec3 bitangent = bitangentWS;
    if (dot(tangent, tangent) < 1.0e-8 || dot(bitangent, bitangent) < 1.0e-8)
    {
        // Derivative fallback for meshes without a valid tangent stream. The
        // asset layer normally generates MikkTSpace tangents, but imported
        // meshes without UVs can still reach this path.
        vec3 dp1 = dFdx(worldPos);
        vec3 dp2 = dFdy(worldPos);
        vec2 duv1 = dFdx(uv);
        vec2 duv2 = dFdy(uv);
        float determinant = duv1.x * duv2.y - duv1.y * duv2.x;
        if (abs(determinant) > 1.0e-8)
        {
            tangent = normalize((dp1 * duv2.y - dp2 * duv1.y) / determinant);
            bitangent = cross(geometricNormalWS, tangent);
        }
    }
    mat3 tbn = mtxFromCols(tangent, bitangent, geometricNormalWS);
    normalWS = normalize(mul(normalTS, tbn));
#else
    normalWS = normalize(geometricNormalWS);
#endif

#ifdef DOUBLE_SIDED
    if (viewSign < 0.0)
    {
        normalWS = -normalWS;
    }
#endif

    surfaceData.normalWS = normalWS;
    surfaceData.geometricNormalWS = normalize(geometricNormalWS);

#ifdef HBG_VIRTUAL_TEXTURE
    surfaceData.emissive = vec3(0.0, 0.0, 0.0);
#else
    vec3 emissive = texture2D(s_emissiveMap, uv).rgb * u_material_emissiveFactor.rgb;
    surfaceData.emissive = max(emissive, vec3(0.0, 0.0, 0.0));
#endif
    surfaceData.contactShadowMask = 0.0;
    surfaceData.contactShadowFade = 0.0;
#ifdef HBG_ADVANCED_MATERIAL
    surfaceData.tangentWS = vec3(0.0, 0.0, 0.0);
    surfaceData.clearCoatMask = 0.0;
    surfaceData.clearCoatRoughness = 0.0;
    surfaceData.clearCoatNormalScale = 1.0;
    surfaceData.transmissionMask = 0.0;
    surfaceData.thickness = 0.0;
    surfaceData.ior = 1.5;
    surfaceData.anisotropy = 0.0;
    surfaceData.anisotropyRotation = 0.0;
    surfaceData.iridescenceMask = 0.0;
    surfaceData.iridescenceThickness = 0.0;
    surfaceData.subsurfaceMask = 0.0;
#endif

    return surfaceData;
}

#endif // HBG_SURFACE_DATA_SC