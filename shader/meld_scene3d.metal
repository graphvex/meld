#include <metal_stdlib>
using namespace metal;

constant uint MELD_CLUSTER_X = 16u;
constant uint MELD_CLUSTER_Y = 9u;
constant uint MELD_CLUSTER_Z = 8u;
constant uint MELD_LIGHT_COUNT = 16u;

struct MeldVertex {
    float4 posMesh;
    float4 normalMat;
    float4 colorRough;
};

struct MeldPointLight {
    float4 posRadius;
    float4 colorIntensity;
};

struct MeldCluster {
    uint mask;
};

struct MeldGBufferPixel {
    float4 worldPosDepth;
    half4 normalMatHalf;
    uint albedoRgba;
    uint frameId;
};

struct MeldSceneUniform {
    uint width;
    uint height;
    uint strideBytes;
    uint flags;
    uint frameId;
    uint lightCount;
    uint gbufferOffsetBytes;
    uint pad0;
    float4 camPos;
    float4 camParams;
    float4x4 viewProj;
    float4x4 viewMat;
    float4x4 cubeModel;
    float4x4 octModel;
    MeldPointLight lights[MELD_LIGHT_COUNT];
};

struct MeldRasterOut {
    float4 clipPos [[position]];
    float3 worldPos;
    float3 worldNormal;
    float4 colorRough;
    float linearDepth;
    float matKind;
};

static inline float3 meld_aces_tonemap(float3 x)
{
    float3 a = x * (2.51f * x + 0.03f);
    float3 b = x * (2.43f * x + 0.59f) + 0.14f;
    return clamp(a / max(b, float3(1e-4f)), 0.0f, 1.0f);
}

static inline float3 meld_linear_to_srgb(float3 c)
{
    float3 lo = c * 12.92f;
    float3 hi = 1.055f * pow(max(c, float3(0.0f)), float3(1.0f / 2.4f)) - 0.055f;
    return select(hi, lo, c <= float3(0.0031308f));
}

static inline uint meld_pack_rgba8(float4 c)
{
    uint r = uint(clamp(c.r, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint g = uint(clamp(c.g, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint b = uint(clamp(c.b, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint a = uint(clamp(c.a, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (r & 0xFFu) | ((g & 0xFFu) << 8u) | ((b & 0xFFu) << 16u) | ((a & 0xFFu) << 24u);
}

static inline float4 meld_unpack_rgba8(uint packed)
{
    return float4(
        float(packed & 0xFFu) / 255.0f,
        float((packed >> 8u) & 0xFFu) / 255.0f,
        float((packed >> 16u) & 0xFFu) / 255.0f,
        float((packed >> 24u) & 0xFFu) / 255.0f
    );
}

static inline float3 meld_sky_color(uint px, uint py, uint w, uint h)
{
    float v = h > 1u ? (float(py) / float(h - 1u)) : 0.0f;
    float u = w > 1u ? (float(px) / float(w - 1u)) : 0.5f;
    float3 topCol = float3(0.012f, 0.018f, 0.036f);
    float3 botCol = float3(0.004f, 0.007f, 0.014f);
    float vignette = 1.0f - 0.25f * length(float2(u - 0.5f, v - 0.5f));
    return mix(topCol, botCol, v) * clamp(vignette, 0.7f, 1.0f);
}

static inline uint meld_cluster_index(uint px, uint py, float linearDepth,
                                      constant MeldSceneUniform &u)
{
    uint tx = min((px * MELD_CLUSTER_X) / max(u.width, 1u), MELD_CLUSTER_X - 1u);
    uint ty = min((py * MELD_CLUSTER_Y) / max(u.height, 1u), MELD_CLUSTER_Y - 1u);
    float nearP = max(u.camPos.w, 0.05f);
    float farP = max(u.camParams.z, nearP + 1.0f);
    float d = clamp(linearDepth, nearP, farP);
    float sliceF = floor(log(d / nearP) / log(farP / nearP) * float(MELD_CLUSTER_Z));
    uint tz = uint(clamp(sliceF, 0.0f, float(MELD_CLUSTER_Z - 1u)));
    return (tz * MELD_CLUSTER_Y + ty) * MELD_CLUSTER_X + tx;
}

static inline float3 meld_eval_surface_albedo(float3 baseCol, float3 worldPos,
                                              float matKind, thread float &roughOut)
{
    if (matKind < 0.5f) {
        float2 grid = abs(fract(worldPos.xz - 0.5f) - 0.5f);
        float lineDist = min(grid.x, grid.y);
        float minorLine = 1.0f - smoothstep(0.012f, 0.032f, lineDist);
        float axisX = 1.0f - smoothstep(0.02f, 0.05f, abs(worldPos.z));
        float axisZ = 1.0f - smoothstep(0.02f, 0.05f, abs(worldPos.x));
        float distFade = exp(-length(worldPos.xz) * 0.095f);

        float3 floorCol = baseCol;
        floorCol = mix(floorCol, float3(0.09f, 0.16f, 0.26f), minorLine * 0.72f * distFade);
        floorCol = mix(floorCol, float3(0.85f, 0.22f, 0.28f), axisX * 0.85f * distFade);
        floorCol = mix(floorCol, float3(0.18f, 0.56f, 0.96f), axisZ * 0.85f * distFade);
        roughOut = mix(0.42f, 0.18f, minorLine * distFade);
        return floorCol;
    }
    return baseCol;
}

static inline float3 meld_shade_clustered(float3 worldPos, float3 worldNormal,
                                          float3 albedo, float roughness,
                                          float matKind, uint px, uint py,
                                          float linearDepth,
                                          constant MeldSceneUniform &u,
                                          device const MeldCluster *clusters)
{
    if (matKind > 2.5f) {
        return meld_aces_tonemap(albedo * 2.4f);
    }

    float3 N = normalize(worldNormal);
    float3 V = normalize(u.camPos.xyz - worldPos);
    float r = clamp(roughness, 0.08f, 0.95f);
    float shininess = mix(96.0f, 10.0f, r);
    float metallic = (matKind > 0.5f && matKind < 1.5f) ? 0.35f : 0.12f;

    float3 sunDir = normalize(float3(0.45f, 0.82f, 0.36f));
    float3 sunCol = float3(0.65f, 0.72f, 0.85f);
    float sunNdotL = max(dot(N, sunDir), 0.0f);
    float3 sunH = normalize(sunDir + V);
    float sunSpec = pow(max(dot(N, sunH), 0.0f), shininess) * mix(0.25f, 0.85f, 1.0f - r);

    float3 hemi = mix(float3(0.025f, 0.032f, 0.052f), float3(0.075f, 0.11f, 0.17f), N.y * 0.5f + 0.5f);
    float3 color = albedo * hemi + (albedo * (1.0f - metallic * 0.5f) * sunNdotL + float3(sunSpec)) * sunCol;

    uint cid = meld_cluster_index(px, py, linearDepth, u);
    uint lightMask = clusters[cid].mask;
    while (lightMask != 0u) {
        uint li = ctz(lightMask);
        lightMask &= (lightMask - 1u);
        if (li >= u.lightCount)
            break;

        MeldPointLight lt = u.lights[li];
        float3 toL = lt.posRadius.xyz - worldPos;
        float distSq = dot(toL, toL);
        float radius = max(lt.posRadius.w, 0.25f);
        float rSq = radius * radius;
        if (distSq >= rSq)
            continue;

        float dist = sqrt(max(distSq, 1e-5f));
        float3 L = toL / dist;
        float nDotL = max(dot(N, L), 0.0f);
        if (nDotL <= 0.0f)
            continue;

        float ratio = clamp(1.0f - (distSq / rSq), 0.0f, 1.0f);
        float atten = (ratio * ratio) / (1.0f + distSq * 0.65f);
        float3 H = normalize(L + V);
        float spec = pow(max(dot(N, H), 0.0f), shininess) * mix(0.35f, 1.25f, 1.0f - r);
        float3 radiance = lt.colorIntensity.rgb * (lt.colorIntensity.w * atten);
        float3 diff = albedo * (1.0f - metallic * 0.4f);
        float3 specTint = mix(float3(1.0f), albedo, metallic);
        color += (diff * nDotL + specTint * spec) * radiance;
    }

    if (matKind > 1.5f && matKind < 2.5f) {
        float rim = pow(1.0f - max(dot(N, V), 0.0f), 2.5f);
        color += float3(0.20f, 0.78f, 0.96f) * (rim * 0.65f);
    }

    if (matKind < 0.5f) {
        float fog = 1.0f - exp(-linearDepth * 0.048f);
        color = mix(color, meld_sky_color(px, py, u.width, u.height), clamp(fog, 0.0f, 0.92f));
    }

    return meld_aces_tonemap(color);
}

static inline MeldRasterOut meld_transform_vertex(uint vid,
                                                  device const MeldVertex *verts,
                                                  constant MeldSceneUniform &u)
{
    MeldVertex v = verts[vid];
    uint meshId = uint(v.posMesh.w + 0.5f);
    float3 localPos = v.posMesh.xyz;
    float3 localNorm = v.normalMat.xyz;
    float4 colorRough = v.colorRough;

    float4 worldPos4;
    float3 worldNorm;
    if (meshId == 1u) {
        worldPos4 = u.cubeModel * float4(localPos, 1.0f);
        worldNorm = normalize((u.cubeModel * float4(localNorm, 0.0f)).xyz);
    } else if (meshId == 2u) {
        worldPos4 = u.octModel * float4(localPos, 1.0f);
        worldNorm = normalize((u.octModel * float4(localNorm, 0.0f)).xyz);
    } else if (meshId >= 16u) {
        uint li = min(meshId - 16u, MELD_LIGHT_COUNT - 1u);
        worldPos4 = float4(localPos + u.lights[li].posRadius.xyz, 1.0f);
        worldNorm = normalize(localNorm);
        colorRough = float4(u.lights[li].colorIntensity.rgb, 0.1f);
    } else {
        worldPos4 = float4(localPos, 1.0f);
        worldNorm = normalize(localNorm);
    }

    float4 viewPos = u.viewMat * worldPos4;
    MeldRasterOut out;
    out.clipPos = u.viewProj * worldPos4;
    out.worldPos = worldPos4.xyz;
    out.worldNormal = worldNorm;
    out.colorRough = colorRough;
    out.linearDepth = max(-viewPos.z, 0.05f);
    out.matKind = v.normalMat.w;
    return out;
}

kernel void meld_cluster_cull(device MeldCluster *clusters [[buffer(0)]],
                              constant MeldSceneUniform &u [[buffer(2)]],
                              uint2 gid [[thread_position_in_grid]])
{
    uint tx = gid.x;
    uint ty = gid.y / MELD_CLUSTER_Z;
    uint tz = gid.y % MELD_CLUSTER_Z;
    if (tx >= MELD_CLUSTER_X || ty >= MELD_CLUSTER_Y || tz >= MELD_CLUSTER_Z)
        return;

    float nearP = max(u.camPos.w, 0.05f);
    float farP = max(u.camParams.z, nearP + 1.0f);
    float tanHalfFov = u.camParams.x;
    float aspect = u.camParams.y;

    float ndcX0 = (float(tx) / float(MELD_CLUSTER_X)) * 2.0f - 1.0f;
    float ndcX1 = (float(tx + 1u) / float(MELD_CLUSTER_X)) * 2.0f - 1.0f;
    float ndcYTop = 1.0f - (float(ty) / float(MELD_CLUSTER_Y)) * 2.0f;
    float ndcYBot = 1.0f - (float(ty + 1u) / float(MELD_CLUSTER_Y)) * 2.0f;

    float z0 = nearP * pow(farP / nearP, float(tz) / float(MELD_CLUSTER_Z));
    float z1 = nearP * pow(farP / nearP, float(tz + 1u) / float(MELD_CLUSTER_Z));

    float sx = aspect * tanHalfFov;
    float sy = tanHalfFov;

    float3 c0 = float3(ndcX0 * z0 * sx, ndcYBot * z0 * sy, -z0);
    float3 c1 = float3(ndcX1 * z0 * sx, ndcYTop * z0 * sy, -z0);
    float3 c2 = float3(ndcX0 * z1 * sx, ndcYBot * z1 * sy, -z1);
    float3 c3 = float3(ndcX1 * z1 * sx, ndcYTop * z1 * sy, -z1);

    float3 minP = min(min(c0, c1), min(c2, c3));
    float3 maxP = max(max(c0, c1), max(c2, c3));

    uint cid = (tz * MELD_CLUSTER_Y + ty) * MELD_CLUSTER_X + tx;
    uint mask = 0u;
    uint nLights = min(u.lightCount, MELD_LIGHT_COUNT);

    for (uint i = 0u; i < nLights; i++) {
        MeldPointLight lt = u.lights[i];
        float3 lv = (u.viewMat * float4(lt.posRadius.xyz, 1.0f)).xyz;
        float r = lt.posRadius.w;
        float3 closest = clamp(lv, minP, maxP);
        float3 diff = lv - closest;
        if (dot(diff, diff) <= r * r)
            mask |= (1u << i);
    }
    clusters[cid].mask = mask;
}

vertex MeldRasterOut meld_forward_vert(uint vid [[vertex_id]],
                                       device const MeldVertex *verts [[buffer(0)]],
                                       constant MeldSceneUniform &u [[buffer(1)]])
{
    return meld_transform_vertex(vid, verts, u);
}

fragment float4 meld_forward_frag(MeldRasterOut in [[stage_in]],
                                  constant MeldSceneUniform &u [[buffer(1)]],
                                  device const MeldCluster *clusters [[buffer(2)]])
{
    uint px = uint(in.clipPos.x);
    uint py = uint(in.clipPos.y);
    float rough = in.colorRough.a;
    float3 albedo = meld_eval_surface_albedo(in.colorRough.rgb, in.worldPos, in.matKind, rough);
    float3 lit = meld_shade_clustered(in.worldPos, in.worldNormal, albedo, rough,
                                      in.matKind, px, py, in.linearDepth, u, clusters);
    return float4(lit, 1.0f);
}

vertex float4 meld_zprepass_vert(uint vid [[vertex_id]],
                                 device const MeldVertex *verts [[buffer(0)]],
                                 constant MeldSceneUniform &u [[buffer(1)]])
{
    MeldRasterOut out = meld_transform_vertex(vid, verts, u);
    return out.clipPos;
}

fragment float4 meld_zprepass_frag()
{
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

vertex MeldRasterOut meld_gbuffer_vert(uint vid [[vertex_id]],
                                       device const MeldVertex *verts [[buffer(0)]],
                                       constant MeldSceneUniform &u [[buffer(1)]])
{
    return meld_transform_vertex(vid, verts, u);
}

[[early_fragment_tests]]
fragment float4 meld_gbuffer_frag(MeldRasterOut in [[stage_in]],
                                  constant MeldSceneUniform &u [[buffer(1)]],
                                  device MeldGBufferPixel *gbuffer [[buffer(2)]])
{
    uint px = uint(in.clipPos.x);
    uint py = uint(in.clipPos.y);
    if (px < u.width && py < u.height) {
        float rough = in.colorRough.a;
        float3 albedo = meld_eval_surface_albedo(in.colorRough.rgb, in.worldPos, in.matKind, rough);
        float3 n = normalize(in.worldNormal);
        uint idx = py * u.width + px;
        gbuffer[idx].worldPosDepth = float4(in.worldPos, in.linearDepth);
        gbuffer[idx].normalMatHalf = half4(half(n.x), half(n.y), half(n.z), half(in.matKind));
        gbuffer[idx].albedoRgba = meld_pack_rgba8(float4(albedo, rough));
        gbuffer[idx].frameId = u.frameId;
    }
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

kernel void meld_deferred_shade(device uchar *dstPixels [[buffer(0)]],
                                device const uchar *sceneData [[buffer(1)]],
                                constant MeldSceneUniform &u [[buffer(2)]],
                                uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= u.width || gid.y >= u.height)
        return;

    device const MeldCluster *clusters = reinterpret_cast<device const MeldCluster *>(sceneData);
    device const MeldGBufferPixel *gbuffer = reinterpret_cast<device const MeldGBufferPixel *>(
        sceneData + u.gbufferOffsetBytes);

    uint idx = gid.y * u.width + gid.x;
    MeldGBufferPixel gp = gbuffer[idx];

    float3 linearCol;
    if (gp.frameId != u.frameId) {
        linearCol = meld_sky_color(gid.x, gid.y, u.width, u.height);
    } else {
        float4 albedoRough = meld_unpack_rgba8(gp.albedoRgba);
        float3 worldNormal = float3(gp.normalMatHalf.xyz);
        float matKind = float(gp.normalMatHalf.w);
        linearCol = meld_shade_clustered(gp.worldPosDepth.xyz, worldNormal,
                                         albedoRough.rgb, albedoRough.a,
                                         matKind, gid.x, gid.y, gp.worldPosDepth.w,
                                         u, clusters);
    }

    float3 srgb = meld_linear_to_srgb(linearCol);
    uint off = gid.y * u.strideBytes + gid.x * 4u;
    dstPixels[off + 0u] = uchar(clamp(srgb.r, 0.0f, 1.0f) * 255.0f + 0.5f);
    dstPixels[off + 1u] = uchar(clamp(srgb.g, 0.0f, 1.0f) * 255.0f + 0.5f);
    dstPixels[off + 2u] = uchar(clamp(srgb.b, 0.0f, 1.0f) * 255.0f + 0.5f);
    dstPixels[off + 3u] = 255u;
}
