#include <metal_stdlib>
using namespace metal;

constexpr sampler linearSampler(coord::normalized, address::clamp_to_edge, filter::linear, mip_filter::nearest);
constant int tile = 16;
constant int fineTile = 4;

float3 searchMotion(texture2d<float, access::sample> reference, texture2d<float, access::sample> other,
                    float2 center, float2 size, float lumaScale, int firstStep)
{
    float2 flow = 0;
    float residual = 0;
    for (int step = firstStep; step >= 1; step /= 2) {
        float lod = step >= 32 ? 4 : step >= 16 ? 3 : step >= 4 ? 2 : step == 2 ? 1 : 0;
        float spacing = max(5.0f, float(step) * 0.5f);
        float samples[9];
        for (int j = 0; j < 9; j++) {
            float2 p = center + float2(j % 3 - 1, j / 3 - 1) * spacing;
            samples[j] = reference.sample(linearSampler, p / size, level(lod)).r * lumaScale;
        }
        float best = 1.e5f;
        float2 bestFlow = flow;
        for (int k = 0; k < 10; k++) {
            float2 candidate = k == 9 ? float2(0) : flow + float2(k % 3 - 1, k / 3 - 1) * step;
            float error = 0;
            for (int j = 0; j < 9; j++) {
                float2 p = center + float2(j % 3 - 1, j / 3 - 1) * spacing + candidate;
                error += abs(samples[j] - other.sample(linearSampler, p / size, level(lod)).r * lumaScale);
            }
            float cost = error + length(candidate) * 0.0008f;
            if (cost < best) {
                best = cost;
                bestFlow = candidate;
                residual = error / 9;
            }
        }
        flow = bestFlow;
    }
    return float3(flow, residual);
}

float matchError(texture2d<float, access::sample> a, texture2d<float, access::sample> b, float2 center, float2 size,
                 float2 displacement, float scale)
{
    float error = 0;
    for (int j = 0; j < 25; ++j) {
        float2 p = center + 3 * float2(j % 5 - 2, j / 5 - 2);
        error += abs(a.sample(linearSampler, p / size, level(0)).r
                     - b.sample(linearSampler, (p + displacement) / size, level(0)).r);
    }
    return error * scale / 25;
}

kernel void estimate(texture2d<float, access::sample> reference [[texture(0)]],
                     texture2d<float, access::sample> other [[texture(1)]],
                     texture2d<float, access::write> field [[texture(2)]], constant float &lumaScale [[buffer(0)]],
                     uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= field.get_width() || gid.y >= field.get_height())
        return;
    float2 size(reference.get_width(), reference.get_height());
    float2 center = (float2(gid) + 0.5f) * tile;
    float3 motion = searchMotion(reference, other, center, size, lumaScale, 8);
    // Recheck fast or poorly matched blocks against a wider, independently seeded search.
    if (motion.z > 0.035f || max(abs(motion.x), abs(motion.y)) >= 14) {
        float3 wider = searchMotion(reference, other, center, size, lumaScale, 32);
        if (wider.z < motion.z) {
            float localError = matchError(reference, other, center, size, motion.xy, lumaScale);
            float wideError = matchError(reference, other, center, size, wider.xy, lumaScale);
            if (wideError + 0.008f < localError)
                motion = wider;
        }
    }
    field.write(float4(motion, 1), gid);
}

constexpr sampler nearestSampler(coord::normalized, address::clamp_to_edge, filter::nearest);

kernel void refine(texture2d<float, access::sample> reference [[texture(0)]],
                   texture2d<float, access::sample> other [[texture(1)]],
                   texture2d<float, access::read> coarse [[texture(2)]],
                   texture2d<float, access::write> out [[texture(3)]], constant float &lumaScale [[buffer(0)]],
                   uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height())
        return;
    float2 center = (float2(gid) + 0.5f) * fineTile;
    float2 size(reference.get_width(), reference.get_height());
    int2 cell = int2(center) / tile;
    int2 last = int2(coarse.get_width(), coarse.get_height()) - 1;
    float samples[5];
    const float2 offsets[] = { float2(0), float2(-2, 0), float2(2, 0), float2(0, -2), float2(0, 2) };
    for (int j = 0; j < 5; ++j)
        samples[j] = reference.sample(linearSampler, (center + offsets[j]) / size, level(0)).r;
    float bestCost = 1e5f;
    float3 best = 0;
    float2 base = coarse.read(uint2(cell)).xy;
    // At an object boundary the nearby blocks can belong to different surfaces.
    // Score their actual displacements on this smaller patch, including a stationary candidate for HUDs.
    const int2 neighbors[] = { int2(0),    int2(0, -1), int2(1, -1), int2(-1, 0), int2(-1, -1),
                               int2(1, 0), int2(-1, 1), int2(0, 1),  int2(1, 1),  int2(0) };
    for (int k = 0; k < 10; ++k) {
        int2 block = clamp(cell + neighbors[k], int2(0), last);
        float2 v = k == 9 ? float2(0) : coarse.read(uint2(block)).xy;
        if (k && all(v == base))
            continue;
        float error = 0;
        for (int j = 0; j < 5; ++j)
            error += abs(samples[j] - other.sample(linearSampler, (center + offsets[j] + v) / size, level(0)).r);
        error *= lumaScale / 5;
        float cost = error + length(center - (float2(block) + 0.5f) * tile) * 0.00045f;
        if (cost < bestCost) {
            best = float3(v, error);
            bestCost = cost;
        }
    }
    out.write(float4(best, 1), gid);
}

float4 samplePicture(texture2d<float, access::sample> picture, float2 uv, float2 lumaSize)
{
    float2 size(picture.get_width(), picture.get_height());
    if (any(size != lumaSize) || any(size <= 1))
        return picture.sample(linearSampler, uv);
    float2 pixel = uv * size - 0.5f;
    float2 base = floor(pixel);
    float2 t = pixel - base;
    if (all(min(t, 1 - t) < 0.001f))
        return picture.sample(nearestSampler, uv);

    // Five bilinear taps approximate a separable Catmull-Rom kernel. Bound the result
    // to the four source texels enclosing the sample to avoid ringing on text and silhouettes.
    float2 left = -0.5f * t * (1 - t) * (1 - t);
    float2 right = -0.5f * t * t * (1 - t);
    float2 inner = 1 - left - right;
    float2 weighted = (t + left - 2 * right) / inner;
    float2 inside = (base + 0.5f + weighted) / size;
    float2 low = (base - 0.5f) / size, high = (base + 2.5f) / size;
    float mid = picture.sample(linearSampler, inside).r;
    float value = mid + left.x * inner.y * (picture.sample(linearSampler, float2(low.x, inside.y)).r - mid)
        + right.x * inner.y * (picture.sample(linearSampler, float2(high.x, inside.y)).r - mid)
        + left.y * inner.x * (picture.sample(linearSampler, float2(inside.x, low.y)).r - mid)
        + right.y * inner.x * (picture.sample(linearSampler, float2(inside.x, high.y)).r - mid);
    float4 taps = picture.gather(linearSampler, uv);
    return float4(
        clamp(value, min(min(taps.x, taps.y), min(taps.z, taps.w)), max(max(taps.x, taps.y), max(taps.z, taps.w))),
        0, 0, 1);
}

struct Phase {
    float t;
    float quantum;
};
kernel void synthesize(texture2d<float, access::sample> a [[texture(0)]],
                       texture2d<float, access::sample> b [[texture(1)]],
                       texture2d<float, access::sample> forward [[texture(2)]],
                       texture2d<float, access::sample> backward [[texture(3)]],
                       texture2d<float, access::write> out [[texture(4)]], constant Phase &phase [[buffer(0)]],
                       constant float2 &lumaSize [[buffer(1)]], uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height())
        return;
    float2 uv = (float2(gid) + 0.5f) / float2(out.get_width(), out.get_height());
    float2 gridSize = float2(forward.get_width(), forward.get_height()) * fineTile;
    float2 gridUV = uv * lumaSize / gridSize;
    float t = phase.t;
    float2 f0 = forward.sample(nearestSampler, gridUV).xy;
    float2 r0 = backward.sample(nearestSampler, gridUV).xy;
    float3 f = forward.sample(nearestSampler, gridUV - f0 * t / gridSize).xyz;
    float3 r = backward.sample(nearestSampler, gridUV - r0 * (1 - t) / gridSize).xyz;
    float4 color;
    // If neither source matches, preserve a real frame at a scene change.
    if (min(f.z, r.z) > 0.09f) {
        color = t < 0.5f ? a.sample(linearSampler, uv) : b.sample(linearSampler, uv);
    } else {
        float2 sourceA = gridUV - f.xy * t / gridSize;
        float2 sourceB = gridUV - r.xy * (1 - t) / gridSize;
        float4 ca = samplePicture(a, uv - f.xy * t / lumaSize, lumaSize);
        float4 cb = samplePicture(b, uv - r.xy * (1 - t) / lumaSize, lumaSize);
        if (length(f.xy + r.xy) <= 1.0f) {
            color = mix(ca, cb, t);
        } else {
            // At an occlusion, use the source whose motion maps back to the same surface.
            float2 fr = backward.sample(nearestSampler, sourceA + f.xy / gridSize).xy;
            float2 rf = forward.sample(nearestSampler, sourceB + r.xy / gridSize).xy;
            float costA = length(f.xy + fr) + length(f.xy - forward.sample(nearestSampler, sourceA).xy) + f.z * 32;
            float costB = length(r.xy + rf) + length(r.xy - backward.sample(nearestSampler, sourceB).xy) + r.z * 32;
            color = costA + t < costB + (1 - t) ? ca : cb;
        }
    }
    if (phase.quantum > 0)
        color = round(color / phase.quantum) * phase.quantum;
    out.write(color, gid);
}

// One 8×8 group samples the whole image. A camera translation needs support across
// the frame before it can move an intact source image.
kernel void cameraMotion(texture2d<float, access::sample> a [[texture(0)]],
                         texture2d<float, access::sample> b [[texture(1)]],
                         device float4 &result [[buffer(0)]], constant float &scale [[buffer(1)]],
                         constant uint &blend [[buffer(2)]], uint lane [[thread_index_in_threadgroup]])
{
    threadgroup float4 samples[64];
    threadgroup uint votes[64];
    float2 size(a.get_width(), a.get_height());
    float2 uv = (float2(lane % 8, lane / 8) + 0.5f) / 8;
    float3 flow = 0;
    if (!blend) {
        flow = searchMotion(a, b, uv * size, size, scale, 8);
        if (flow.z > 0.035f || max(abs(flow.x), abs(flow.y)) >= 14) {
            float3 wide = searchMotion(a, b, uv * size, size, scale, 32);
            if (wide.z + 0.004f < flow.z)
                flow = wide;
        }
    }
    float difference = abs(a.sample(linearSampler, uv, level(4)).r - b.sample(linearSampler, uv, level(4)).r) * scale;
    samples[lane] = float4(flow, difference);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint support = 0;
    if (!blend && flow.z < 0.045f) {
        for (uint j = 0; j < 64; ++j)
            support += samples[j].z < 0.045f && distance(flow.xy, samples[j].xy) <= 1.0f;
    }
    votes[lane] = support;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lane == 0) {
        uint winner = 0;
        float change = 0;
        for (uint j = 0; j < 64; ++j) {
            if (votes[j] > votes[winner]) winner = j;
            change += samples[j].w;
        }
        bool cut = change / 64 > 0.20f && votes[winner] < 32;
        float2 pan = votes[winner] >= 32 ? samples[winner].xy : float2(0);
        result = float4(pan, blend && !cut ? 1.0f : 0.0f, 0);
    }
}

kernel void synthesizeWholeFrame(texture2d<float, access::sample> a [[texture(0)]],
                                 texture2d<float, access::sample> b [[texture(1)]],
                                 texture2d<float, access::write> out [[texture(4)]],
                                 constant Phase &phase [[buffer(0)]], constant float2 &size [[buffer(1)]],
                                 constant float4 &motion [[buffer(2)]], uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height()) return;
    float2 uv = (float2(gid) + 0.5f) / float2(out.get_width(), out.get_height());
    float4 color;
    if (motion.z > 0) {
        color = mix(a.sample(nearestSampler, uv), b.sample(nearestSampler, uv), phase.t);
    } else {
        float2 delta = motion.xy / size;
        float2 fromA = uv - phase.t * delta;
        float2 fromB = uv + (1 - phase.t) * delta;
        bool useA = phase.t < 0.5f;
        if (any(fromA < 0) || any(fromA > 1)) useA = false;
        else if (any(fromB < 0) || any(fromB > 1)) useA = true;
        color = useA ? samplePicture(a, fromA, size) : samplePicture(b, fromB, size);
    }
    if (phase.quantum > 0) color = round(color / phase.quantum) * phase.quantum;
    out.write(color, gid);
}
