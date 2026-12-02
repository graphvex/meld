#include <metal_stdlib>
using namespace metal;

struct MeldSceneUniform {
    uint width;
    uint height;
    uint strideBytes;
    uint flags;
    float4 camPos;
    float4 camRight;
    float4 camUp;
    float4 camForward;
    float4 cubeVerts[8];
    float4 octVerts[6];
};

constant uint kCubeTris[12][3] = {
    { 4u, 5u, 6u }, { 4u, 6u, 7u },
    { 1u, 0u, 3u }, { 1u, 3u, 2u },
    { 0u, 4u, 7u }, { 0u, 7u, 3u },
    { 5u, 1u, 2u }, { 5u, 2u, 6u },
    { 3u, 7u, 6u }, { 3u, 6u, 2u },
    { 0u, 1u, 5u }, { 0u, 5u, 4u }
};

constant uint kOctTris[8][3] = {
    { 2u, 4u, 0u }, { 2u, 0u, 5u }, { 2u, 5u, 1u }, { 2u, 1u, 4u },
    { 3u, 0u, 4u }, { 3u, 5u, 0u }, { 3u, 1u, 5u }, { 3u, 4u, 1u }
};

constant uint kCubeEdges[12][2] = {
    { 0u, 1u }, { 1u, 2u }, { 2u, 3u }, { 3u, 0u },
    { 4u, 5u }, { 5u, 6u }, { 6u, 7u }, { 7u, 4u },
    { 0u, 4u }, { 1u, 5u }, { 2u, 6u }, { 3u, 7u }
};

constant uint kOctEdges[12][2] = {
    { 2u, 0u }, { 2u, 1u }, { 2u, 4u }, { 2u, 5u },
    { 3u, 0u }, { 3u, 1u }, { 3u, 4u }, { 3u, 5u },
    { 0u, 4u }, { 4u, 1u }, { 1u, 5u }, { 5u, 0u }
};

static inline bool intersectSphere(float3 ro, float3 rd, float r2) {
    float b = dot(ro, rd);
    float c = dot(ro, ro) - r2;
    return (b * b - c) >= 0.0f;
}

static inline bool intersectTri(float3 ro, float3 rd,
                                float3 v0, float3 v1, float3 v2,
                                thread float &outT,
                                thread float &outU,
                                thread float &outV,
                                thread float3 &outN) {
    float3 e1 = v1 - v0;
    float3 e2 = v2 - v0;
    float3 p = cross(rd, e2);
    float det = dot(e1, p);
    if (fabs(det) < 1e-6f) {
        return false;
    }
    float invDet = 1.0f / det;
    float3 tvec = ro - v0;
    float u = dot(tvec, p) * invDet;
    if (u < 0.0f || u > 1.0f) {
        return false;
    }
    float3 q = cross(tvec, e1);
    float v = dot(rd, q) * invDet;
    if (v < 0.0f || (u + v) > 1.0f) {
        return false;
    }
    float t = dot(e2, q) * invDet;
    if (t <= 0.05f) {
        return false;
    }
    float3 n = normalize(cross(e1, e2));
    if (dot(n, rd) > 0.0f) {
        n = -n;
    }
    outT = t;
    outU = u;
    outV = v;
    outN = n;
    return true;
}

static inline float raySegmentDist(float3 ro, float3 rd,
                                   float3 a, float3 b,
                                   thread float &outT) {
    float3 u = rd;
    float3 v = b - a;
    float3 w = ro - a;
    float aDot = dot(u, u);
    float bDot = dot(u, v);
    float cDot = dot(v, v);
    float dDot = dot(u, w);
    float eDot = dot(v, w);
    float denom = aDot * cDot - bDot * bDot;
    float sc = 0.0f;
    float tc = 0.0f;
    if (denom < 1e-6f) {
        tc = clamp(eDot / max(cDot, 1e-6f), 0.0f, 1.0f);
        sc = max(0.05f, dot(a + v * tc - ro, u));
    } else {
        sc = (bDot * eDot - cDot * dDot) / denom;
        tc = (aDot * eDot - bDot * dDot) / denom;
        tc = clamp(tc, 0.0f, 1.0f);
        sc = max(0.05f, dot(a + v * tc - ro, u));
    }
    float3 pRay = ro + u * sc;
    float3 pSeg = a + v * tc;
    outT = sc;
    return length(pRay - pSeg);
}

static inline float3 shadeSurface(float3 n, float3 rd, float3 baseCol, float3 rimCol) {
    float3 keyDir = normalize(float3(0.55f, 0.85f, 0.45f));
    float3 fillDir = normalize(float3(-0.65f, 0.35f, -0.55f));
    float3 viewDir = -rd;
    float ndl = max(dot(n, keyDir), 0.0f);
    float fill = max(dot(n, fillDir), 0.0f) * 0.28f;
    float rim = pow(clamp(1.0f - max(dot(n, viewDir), 0.0f), 0.0f, 1.0f), 2.5f);
    float3 halfV = normalize(keyDir + viewDir);
    float spec = pow(max(dot(n, halfV), 0.0f), 28.0f) * 0.35f;
    float lit = 0.24f + 0.72f * ndl + fill;
    return clamp(baseCol * lit + rimCol * (rim * 0.42f + spec), 0.0f, 1.0f);
}

kernel void meld_scene3d_render(device uchar *dst [[buffer(0)]],
                                constant MeldSceneUniform &u [[buffer(2)]],
                                uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= u.width || gid.y >= u.height) {
        return;
    }

    float fw = max(float(u.width), 1.0f);
    float fh = max(float(u.height), 1.0f);
    float ndcX = ((float(gid.x) + 0.5f) / fw) * 2.0f - 1.0f;
    float ndcY = 1.0f - ((float(gid.y) + 0.5f) / fh) * 2.0f;

    float tanHalfFov = u.camPos.w;
    float aspect = u.camRight.w;
    float3 ro = u.camPos.xyz;
    float3 rd = normalize(u.camForward.xyz +
                          u.camRight.xyz * (ndcX * aspect * tanHalfFov) +
                          u.camUp.xyz * (ndcY * tanHalfFov));

    float bgT = clamp((float(gid.y) + 0.5f) / fh, 0.0f, 1.0f);
    float3 col = mix(float3(10.0f, 15.0f, 28.0f), float3(17.0f, 25.0f, 44.0f), bgT) / 255.0f;
    float horizon = exp(-fabs(rd.y + 0.04f) * 14.0f);
    col += float3(0.03f, 0.08f, 0.14f) * horizon;

    float bestT = 1e9f;
    float gridY = u.camUp.w;
    if (rd.y < -1e-4f) {
        float tg = (gridY - ro.y) / rd.y;
        if (tg > 0.1f && tg < 45.0f) {
            float3 gp = ro + rd * tg;
            float dist = length(gp.xz);
            float fade = exp(-dist * 0.11f);
            if (fade > 0.01f) {
                float cell = 0.8f;
                float2 coord = gp.xz / cell;
                float2 fracG = fabs(fract(coord - 0.5f) - 0.5f);
                float pxWidth = max(0.014f, tg * tanHalfFov * 2.2f / fh);
                float lineX = 1.0f - smoothstep(0.0f, pxWidth * 1.4f, fracG.x * cell);
                float lineZ = 1.0f - smoothstep(0.0f, pxWidth * 1.4f, fracG.y * cell);
                float gridA = max(lineX, lineZ) * 0.42f * fade;
                float3 gridCol = float3(0.18f, 0.30f, 0.48f);

                float axisX = 1.0f - smoothstep(0.0f, pxWidth * 2.1f, fabs(gp.z));
                float axisZ = 1.0f - smoothstep(0.0f, pxWidth * 2.1f, fabs(gp.x));
                if (axisX > 0.05f) {
                    gridCol = mix(gridCol, float3(0.95f, 0.36f, 0.38f), axisX);
                    gridA = max(gridA, axisX * 0.78f * fade);
                }
                if (axisZ > 0.05f) {
                    gridCol = mix(gridCol, float3(0.32f, 0.64f, 0.98f), axisZ);
                    gridA = max(gridA, axisZ * 0.78f * fade);
                }
                col = mix(col, gridCol, clamp(gridA, 0.0f, 1.0f));
                bestT = tg;
            }
        }
    }

    bool wire = (u.flags & 1u) != 0u;
    float boundR = max(u.cubeVerts[0].w, 2.2f);
    if (intersectSphere(ro, rd, boundR * boundR)) {
        if (!wire) {
            float hitT = bestT;
            float3 hitCol = col;
            bool hitMesh = false;
            float3 cubeBase = float3(0.14f, 0.44f, 0.74f);
            float3 cubeRim = float3(0.56f, 0.88f, 1.0f);
            float3 octBase = float3(0.95f, 0.56f, 0.14f);
            float3 octRim = float3(1.0f, 0.92f, 0.55f);

            for (uint i = 0u; i < 12u; i++) {
                float t = 0.0f;
                float bu = 0.0f;
                float bv = 0.0f;
                float3 n = float3(0.0f, 1.0f, 0.0f);
                if (intersectTri(ro, rd,
                                 u.cubeVerts[kCubeTris[i][0]].xyz,
                                 u.cubeVerts[kCubeTris[i][1]].xyz,
                                 u.cubeVerts[kCubeTris[i][2]].xyz,
                                 t, bu, bv, n)) {
                    if (t < hitT) {
                        hitT = t;
                        hitCol = shadeSurface(n, rd, cubeBase, cubeRim);
                        hitMesh = true;
                    }
                }
            }

            float octR = max(u.octVerts[0].w, 1.25f);
            if (intersectSphere(ro, rd, octR * octR)) {
                for (uint i = 0u; i < 8u; i++) {
                    float t = 0.0f;
                    float bu = 0.0f;
                    float bv = 0.0f;
                    float3 n = float3(0.0f, 1.0f, 0.0f);
                    if (intersectTri(ro, rd,
                                     u.octVerts[kOctTris[i][0]].xyz,
                                     u.octVerts[kOctTris[i][1]].xyz,
                                     u.octVerts[kOctTris[i][2]].xyz,
                                     t, bu, bv, n)) {
                        if (t < hitT) {
                            hitT = t;
                            hitCol = shadeSurface(n, rd, octBase, octRim);
                            hitMesh = true;
                        }
                    }
                }
            }

            if (hitMesh) {
                col = hitCol;
                bestT = hitT;
            }
        }

        float pxScale = tanHalfFov * 2.0f / fh;
        float cubeWireR = wire ? 2.2f : 1.35f;
        float octWireR = wire ? 2.0f : 1.30f;
        for (uint e = 0u; e < 12u; e++) {
            float tSeg = 0.0f;
            float d = raySegmentDist(ro, rd,
                                     u.cubeVerts[kCubeEdges[e][0]].xyz,
                                     u.cubeVerts[kCubeEdges[e][1]].xyz,
                                     tSeg);
            float thresh = max(0.004f, tSeg * pxScale * cubeWireR);
            if (d < thresh && (wire || tSeg <= bestT + 0.08f)) {
                float a = (1.0f - smoothstep(thresh * 0.25f, thresh, d)) * (wire ? 0.95f : 0.72f);
                float3 eCol = wire ? float3(0.22f, 0.78f, 0.98f) : float3(0.73f, 0.90f, 0.99f);
                col = mix(col, eCol, a);
            }
        }

        for (uint e = 0u; e < 12u; e++) {
            float tSeg = 0.0f;
            float d = raySegmentDist(ro, rd,
                                     u.octVerts[kOctEdges[e][0]].xyz,
                                     u.octVerts[kOctEdges[e][1]].xyz,
                                     tSeg);
            float thresh = max(0.004f, tSeg * pxScale * octWireR);
            if (d < thresh && (wire || tSeg <= bestT + 0.08f)) {
                float a = (1.0f - smoothstep(thresh * 0.25f, thresh, d)) * (wire ? 0.96f : 0.85f);
                float3 eCol = float3(0.99f, 0.88f, 0.30f);
                col = mix(col, eCol, a);
            }
        }
    }

    ulong off = ulong(gid.y) * ulong(u.strideBytes) + ulong(gid.x) * 4ul;
    dst[off + 0ul] = uchar(clamp(col.r * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[off + 1ul] = uchar(clamp(col.g * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[off + 2ul] = uchar(clamp(col.b * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[off + 3ul] = 255u;
}
