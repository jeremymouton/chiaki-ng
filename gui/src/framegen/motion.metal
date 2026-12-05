#include <metal_stdlib>
using namespace metal;

constexpr sampler linearSampler(coord::normalized, address::clamp_to_edge, filter::linear, mip_filter::nearest);
constant int tile = 16;
constant int fineTile = 4;

float3 searchMotion(texture2d<float, access::sample> reference, texture2d<float, access::sample> other,
                    float2 center, float2 size, float lumaScale, int firstStep, float2 start)
{
    float2 flow = start;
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
    float3 motion = searchMotion(reference, other, center, size, lumaScale, 8, 0);
    // Recheck fast or poorly matched blocks against a wider, independently seeded search.
    if (motion.z > 0.035f || max(abs(motion.x), abs(motion.y)) >= 14) {
        float3 wider = searchMotion(reference, other, center, size, lumaScale, 32, 0);
        if (wider.z < motion.z) {
            float localError = matchError(reference, other, center, size, motion.xy, lumaScale);
            float wideError = matchError(reference, other, center, size, wider.xy, lumaScale);
            if (wideError + 0.008f < localError)
                motion = wider;
        }
    }
    field.write(float4(motion, 1), gid);
}

// A search from rest loses a fast pan. The flow of the pair before, carried one step on, is within
// a few pixels of this pair's motion, so a short search from there finds the blocks that one missed.
// `direction` is 1 from the earlier frame to the later one and -1 back.
kernel void followFlow(texture2d<float, access::sample> reference [[texture(0)]],
                       texture2d<float, access::sample> other [[texture(1)]],
                       texture2d<float, access::read> field [[texture(2)]],
                       texture2d<float, access::write> out [[texture(3)]],
                       texture2d<float, access::sample> flow [[texture(4)]], constant float &lumaScale [[buffer(0)]],
                       constant float &direction [[buffer(1)]], uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height())
        return;
    float2 size(reference.get_width(), reference.get_height());
    float2 center = (float2(gid) + 0.5f) * tile;
    float3 motion = field.read(gid).xyz;
    // The flow is in pixels of its own field, on the pixels of the frame before the earlier one.
    float2 scale = 1.0f / float2(flow.get_width(), flow.get_height());
    float steps = direction > 0 ? 1 : 2;
    float2 v = flow.sample(linearSampler, center / size).xy * scale;
    for (int i = 0; i < 2; ++i)
        v = flow.sample(linearSampler, center / size - v * steps).xy * scale;
    float3 followed = searchMotion(reference, other, center, size, lumaScale, 4, direction * v * size);
    if (followed.z < motion.z
        && matchError(reference, other, center, size, followed.xy, lumaScale) + 0.004f
            < matchError(reference, other, center, size, motion.xy, lumaScale))
        motion = followed;
    out.write(float4(motion, 1), gid);
}

constexpr sampler nearestSampler(coord::normalized, address::clamp_to_edge, filter::nearest);

// Match the central patch first. The wider neighborhood breaks ties on repeated texture.
float contextError(texture2d<float, access::sample> other, float2 center, float2 size, float scale,
                   thread const float *inner, thread const float *outer)
{
    float error = 0;
    for (int j = 0; j < 9; ++j) {
        float2 offset(j % 3 - 1, j / 3 - 1);
        float nearValue = other.sample(linearSampler, (center + 4 * offset) / size, level(1)).r;
        float farValue = other.sample(linearSampler, (center + 18 * offset) / size, level(2)).r;
        error += abs(inner[j] - nearValue) * scale + 0.45f * min(abs(outer[j] - farValue) * scale, 0.12f);
    }
    return error / 9;
}

kernel void propagate(texture2d<float, access::sample> reference [[texture(0)]],
                      texture2d<float, access::sample> other [[texture(1)]],
                      texture2d<float, access::read> coarse [[texture(2)]],
                      texture2d<float, access::write> out [[texture(3)]], constant float &scale [[buffer(0)]],
                      uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height()) return;
    float2 size(reference.get_width(), reference.get_height());
    float2 center = (float2(gid) + 0.5f) * tile;
    int2 last = int2(out.get_width(), out.get_height()) - 1;
    const int2 offsets[] = {int2(0), int2(-1,0), int2(1,0), int2(0,-1), int2(0,1),
                            int2(-1,-1), int2(1,-1), int2(-1,1), int2(1,1),
                            int2(-2,0), int2(2,0), int2(0,-2), int2(0,2)};
    float2 candidates[13];
    float referencePatch[9], surround[9];
    for (int j = 0; j < 9; ++j) {
        float2 offset(j % 3 - 1, j / 3 - 1);
        referencePatch[j] = reference.sample(linearSampler, (center + 4 * offset) / size, level(1)).r;
        surround[j] = reference.sample(linearSampler, (center + 18 * offset) / size, level(2)).r;
    }
    float bestCost = 1e5f;
    float2 best = 0;
    int count = 0;
    for (int k = 0; k < 13; ++k) {
        float2 v = coarse.read(uint2(clamp(int2(gid) + offsets[k], int2(0), last))).xy;
        bool seen = false;
        for (int n = 0; n < count; ++n) seen |= all(candidates[n] == v);
        if (seen) continue;
        candidates[count++] = v;
        float cost = contextError(other, center + v, size, scale, referencePatch, surround)
            + length(float2(offsets[k])) * 0.0006f;
        if (cost < bestCost) {
            bestCost = cost;
            best = v;
        }
    }
    if (bestCost > 0.004f) {
        for (int k = 0; k < 49; ++k) {
            float2 v = 8 * float2(k % 7 - 3, k / 7 - 3);
            float cost = contextError(other, center + v, size, scale, referencePatch, surround);
            if (cost + 0.0002f < bestCost) {
                bestCost = cost;
                best = v;
            }
        }
    }
    for (int step = 4; step >= 1 && bestCost > 0.001f; step /= 2) {
        float2 seed = best;
        for (int k = 0; k < 9; ++k) {
            if (k == 4) continue;
            float2 v = seed + step * float2(k % 3 - 1, k / 3 - 1);
            float cost = contextError(other, center + v, size, scale, referencePatch, surround);
            if (cost + 0.0002f < bestCost) {
                bestCost = cost;
                best = v;
            }
        }
    }
    out.write(float4(best, coarse.read(gid).xy), gid);
}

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
    const float2 offsets[] = { float2(0), float2(-2,0), float2(2,0), float2(0,-2), float2(0,2),
                              float2(-10,-5), float2(10,5), float2(-5,10), float2(5,-10) };
    float samples[9];
    for (int j = 0; j < 9; ++j)
        samples[j] = reference.sample(linearSampler, (center + offsets[j]) / size, level(j < 5 ? 0 : 2)).r;
    float bestCost = 1e5f;
    float3 best = 0;
    const int2 neighbors[] = { int2(0), int2(0,-1), int2(1,-1), int2(-1,0), int2(-1,-1),
                               int2(1,0), int2(-1,1), int2(0,1), int2(1,1) };
    float2 base = coarse.read(uint2(cell)).xy;
    for (int k = 0; k < 19; ++k) {
        int2 block = clamp(cell + neighbors[k % 9], int2(0), last);
        float4 pair = coarse.read(uint2(block));
        float2 v = k == 18 ? float2(0) : k < 9 ? pair.xy : pair.zw;
        if ((k && all(v == base)) || (k >= 9 && k < 18 && all(v == pair.xy))) continue;
        float local = 0, context = 0;
        for (int j = 0; j < 9; ++j) {
            float val = other.sample(linearSampler, (center + offsets[j] + v) / size, level(j < 5 ? 0 : 2)).r;
            float error = abs(samples[j] - val) * lumaScale;
            if (j < 5)
                local += error;
            else
                context += min(error, 0.12f);
        }
        local /= 5;
        float cost = local + 0.16f * context + length(center - (float2(block) + 0.5f) * tile) * 0.00025f;
        if (cost < bestCost) {
            best = float3(v, local);
            bestCost = cost;
        }
    }
    out.write(float4(best, 1), gid);
}

// A rapid turn can exceed the search range across most of the frame. Check both
// motion directions before allowing any generated phase from this pair on screen.
// A scene cut has no in-between. Two shots of similar brightness differ little pixel by pixel, but in
// how their luma is spread; a flare within one shot can pass for a cut, which only holds a frame. The
// thresholds keep all 33 cuts of the Sintel trailer and 150 s of Tears of Steel, and hold one of 70
// pairs of fast action. Call clearShots, then sampleShots after a barrier in every lane, then newShot
// after another barrier.
struct Shots {
    atomic_int spread[32];
    float difference[64];
};

void clearShots(threadgroup Shots& shots, uint lane)
{
    if (lane < 32)
        atomic_store_explicit(&shots.spread[lane], 0, memory_order_relaxed);
}

// Luma levels of a 32×32 grid of quarter-size texels, counted up for one picture and down for the other.
void sampleShots(threadgroup Shots& shots, uint lane, texture2d<float, access::sample> before,
                 texture2d<float, access::sample> after, float scale)
{
    float2 texels(before.get_width(2), before.get_height(2));
    float difference = 0;
    for (uint i = 0; i < 16; ++i) {
        float2 cell(4 * (lane % 8) + i % 4, 4 * (lane / 8) + i / 4);
        float2 at = (floor((cell + 0.5f) / 32 * texels) + 0.5f) / texels;
        float a = before.sample(linearSampler, at, level(2)).r * scale, b = after.sample(linearSampler, at, level(2)).r * scale;
        difference += abs(a - b);
        atomic_fetch_add_explicit(&shots.spread[min(int(a * 255 + 0.5f), 255) >> 3], 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&shots.spread[min(int(b * 255 + 0.5f), 255) >> 3], -1, memory_order_relaxed);
    }
    shots.difference[lane] = difference;
}

bool newShot(threadgroup Shots& shots)
{
    float difference = 0;
    int moved = 0;
    for (uint j = 0; j < 64; ++j)
        difference += shots.difference[j];
    for (uint j = 0; j < 32; ++j)
        moved += abs(atomic_load_explicit(&shots.spread[j], memory_order_relaxed));
    return difference >= 1024 * 9 / 255.0f && float(moved) >= 0.28f * 1024;
}

// Most of 256 sampled points have no motion that explains them, or the shot changed.
bool untracked(threadgroup uint* rejected, threadgroup float* changes, threadgroup Shots& shots)
{
    uint total = 0;
    float totalChange = 0;
    for (uint i = 0; i < 64; ++i) {
        total += rejected[i];
        totalChange += changes[i];
    }
    // A textured moving subject can legitimately disagree over part of the screen.
    return (total >= 210 && totalChange / 256 > 0.035f) || newShot(shots);
}

kernel void assessMotion(texture2d<float, access::sample> a [[texture(0)]],
                         texture2d<float, access::sample> b [[texture(1)]],
                         texture2d<float, access::sample> forward [[texture(2)]],
                         texture2d<float, access::sample> backward [[texture(3)]],
                         device uint &hold [[buffer(0)]], constant float &scale [[buffer(1)]],
                         uint lane [[thread_index_in_threadgroup]])
{
    threadgroup uint rejected[64];
    threadgroup float changes[64];
    threadgroup Shots shots;
    clearShots(shots, lane);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    sampleShots(shots, lane, a, b, scale);
    float2 size(a.get_width(), a.get_height());
    float2 grid = float2(forward.get_width(), forward.get_height()) * fineTile;
    uint count = 0;
    float change = 0;
    for (uint i = lane; i < 256; i += 64) {
        float2 p = (float2(i % 16, i / 16) + 0.5f) * size / 16;
        float3 f = forward.sample(nearestSampler, p / grid).xyz;
        float2 mapped = p + f.xy;
        float3 r = backward.sample(nearestSampler, mapped / grid).xyz;
        float original = a.sample(linearSampler, p / size, level(1)).r;
        change += min(abs(original - b.sample(linearSampler, p / size, level(1)).r) * scale, 0.15f);
        float residual = abs(original
                             - b.sample(linearSampler, mapped / size, level(1)).r) * scale;
        count += any(mapped < 0) || any(mapped >= size) || length(f.xy + r.xy) > 4
            || residual > 0.07f || f.z > 0.06f;
    }
    rejected[lane] = count;
    changes[lane] = change;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lane == 0)
        hold = untracked(rejected, changes, shots);
}

// Largest luma difference over a short row of samples carried along `mapped - p`: on noise, a
// wrong vector matches one sample by chance but not a patch.
float rowResidual(texture2d<float, access::sample> a, texture2d<float, access::sample> b, float2 p, float2 mapped,
                  float2 size, float scale)
{
    float residual = 0;
    for (int k = -1; k <= 1; ++k) {
        float2 o = float2(4 * k, 0);
        residual = max(residual, abs(a.sample(linearSampler, (p + o) / size, level(1)).r
                                     - b.sample(linearSampler, (mapped + o) / size, level(1)).r) * scale);
    }
    return residual;
}

// Vision's flow judged on the same terms. A pair is held only when neither motion source tracks it.
kernel void assessFlow(texture2d<float, access::sample> a [[texture(0)]],
                       texture2d<float, access::sample> b [[texture(1)]],
                       texture2d<float, access::sample> flow [[texture(2)]],
                       device uint &hold [[buffer(0)]], constant float &scale [[buffer(1)]],
                       uint lane [[thread_index_in_threadgroup]])
{
    threadgroup uint rejected[64];
    threadgroup float changes[64];
    threadgroup Shots shots;
    clearShots(shots, lane);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    sampleShots(shots, lane, a, b, scale);
    float2 size(a.get_width(), a.get_height());
    float2 flowScale = size / float2(flow.get_width(), flow.get_height());
    uint count = 0;
    float change = 0;
    for (uint i = lane; i < 256; i += 64) {
        float2 p = (float2(i % 16, i / 16) + 0.5f) * size / 16;
        // The flow is the pair before's, on the pixels of the frame before A.
        float2 back = flow.sample(linearSampler, p / size).xy * flowScale;
        float2 mapped = p + flow.sample(linearSampler, (p - back) / size).xy * flowScale;
        change += min(abs(a.sample(linearSampler, p / size, level(1)).r - b.sample(linearSampler, p / size, level(1)).r) * scale, 0.15f);
        count += any(mapped < 0) || any(mapped >= size) || rowResidual(a, b, p, mapped, size, scale) > 0.07f;
    }
    rejected[lane] = count;
    changes[lane] = change;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lane == 0)
        hold = hold && untracked(rejected, changes, shots);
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

constant float2 trajectoryTaps[5] = { float2(0), float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1) };

// Disagreement between the two source frames along a straight path through uv, where v is
// the displacement from frame A to frame B in luma pixels.
float trajectoryError(texture2d<float, access::sample> lumaA, texture2d<float, access::sample> lumaB, float2 uv,
                      float2 v, float t, float2 lumaSize)
{
    float error = 0;
    for (int i = 0; i < 5; ++i) {
        float2 p = uv + trajectoryTaps[i] / lumaSize;
        error += abs(lumaA.sample(linearSampler, p - v * t / lumaSize, level(0)).r
                     - lumaB.sample(linearSampler, p + v * (1 - t) / lumaSize, level(0)).r);
    }
    return error;
}

// The motion grid has one vector per 4×4 block. Choosing each pixel's vector from the
// neighbouring blocks keeps outlines on the moving object instead of on the grid.
float3 pixelMotion(texture2d<float, access::sample> field, texture2d<float, access::sample> lumaA,
                   texture2d<float, access::sample> lumaB, float2 cell, float2 uv, float t, float direction,
                   float2 lumaSize, float scale)
{
    float2 step = 1 / float2(field.get_width(), field.get_height());
    const float3 own = field.sample(nearestSampler, cell).xyz;
    float3 best = own;
    float bestCost = -1;
    for (int i = 1; i < 5; ++i) {
        float3 v = field.sample(nearestSampler, cell + trajectoryTaps[i] * step).xyz;
        // An outline separates clearly different motion, and the block that straddles it matches
        // worse than its neighbour. Small differences elsewhere are estimation noise.
        if (distance(v.xy, own.xy) < 1.5f || v.z + 0.015f >= own.z) continue;
        if (bestCost < 0)
            bestCost = trajectoryError(lumaA, lumaB, uv, direction * own.xy, t, lumaSize) * scale;
        float cost = trajectoryError(lumaA, lumaB, uv, direction * v.xy, t, lumaSize) * scale + 0.01f;
        if (cost < bestCost) {
            bestCost = cost;
            best = v;
        }
    }
    return best;
}

struct Phase {
    float t;
    float quantum;
    float lumaScale;
};
kernel void synthesize(texture2d<float, access::sample> a [[texture(0)]],
                       texture2d<float, access::sample> b [[texture(1)]],
                       texture2d<float, access::sample> forward [[texture(2)]],
                       texture2d<float, access::sample> backward [[texture(3)]],
                       texture2d<float, access::write> out [[texture(4)]], texture2d<float, access::sample> lumaA [[texture(5)]],
                       texture2d<float, access::sample> lumaB [[texture(6)]], constant Phase &phase [[buffer(0)]],
                       constant float2 &lumaSize [[buffer(1)]], constant uint &hold [[buffer(2)]],
                       uint2 gid [[thread_position_in_grid]])
{
    if (hold || gid.x >= out.get_width() || gid.y >= out.get_height())
        return;
    float2 uv = (float2(gid) + 0.5f) / float2(out.get_width(), out.get_height());
    float2 gridSize = float2(forward.get_width(), forward.get_height()) * fineTile;
    float2 gridUV = uv * lumaSize / gridSize;
    float t = phase.t;
    float2 f0 = forward.sample(nearestSampler, gridUV).xy;
    float2 r0 = backward.sample(nearestSampler, gridUV).xy;
    float3 f = forward.sample(nearestSampler, gridUV - f0 * t / gridSize).xyz;
    float3 r = backward.sample(nearestSampler, gridUV - r0 * (1 - t) / gridSize).xyz;
    // Where the two directions agree, the block vectors already fit; reconsider only outlines and occlusions.
    if (length(f.xy + r.xy) > 1.0f) {
        f = pixelMotion(forward, lumaA, lumaB, gridUV - f0 * t / gridSize, uv, t, 1, lumaSize, phase.lumaScale);
        r = pixelMotion(backward, lumaA, lumaB, gridUV - r0 * (1 - t) / gridSize, uv, t, -1, lumaSize, phase.lumaScale);
    }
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
            // Preserve fine texture when two apparently consistent vectors land on
            // different detail. Use the same luma decision for every color plane.
            float alignedA = lumaA.sample(linearSampler, uv - f.xy * t / lumaSize, level(0)).r;
            float alignedB = lumaB.sample(linearSampler, uv - r.xy * (1 - t) / lumaSize, level(0)).r;
            float mismatch = abs(alignedA - alignedB) * phase.lumaScale;
            color = mismatch > 0.012f ? (t < 0.5f ? ca : cb) : mix(ca, cb, t);
        } else {
            // At an occlusion, use the source whose motion maps back to the same surface.
            float2 fr = backward.sample(nearestSampler, sourceA + f.xy / gridSize).xy;
            float2 rf = forward.sample(nearestSampler, sourceB + r.xy / gridSize).xy;
            float costA = length(f.xy + fr) + length(f.xy - forward.sample(nearestSampler, sourceA).xy) + f.z * 32;
            float costB = length(r.xy + rf) + length(r.xy - backward.sample(nearestSampler, sourceB).xy) + r.z * 32;
            float2 va = f.xy / lumaSize, vb = -r.xy / lumaSize;
            float2 a1 = uv - t * va, b1 = uv + (1 - t) * va;
            float2 a2 = uv - t * vb, b2 = uv + (1 - t) * vb;
            float err1 = abs(lumaA.sample(linearSampler, a1, level(1)).r - lumaB.sample(linearSampler, b1, level(1)).r) * phase.lumaScale;
            float err2 = abs(lumaA.sample(linearSampler, a2, level(1)).r - lumaB.sample(linearSampler, b2, level(1)).r) * phase.lumaScale;
            float balance = clamp(costA, 0.0f, 6.0f) - clamp(costB, 0.0f, 6.0f) + 72 * (err1 - err2) + (2 * t - 1);
            color = mix(ca, cb, smoothstep(-0.25f, 0.25f, balance));
        }
    }
    if (phase.quantum > 0)
        color = round(color / phase.quantum) * phase.quantum;
    out.write(color, gid);
}

// Frame B carried on along its motion, at phase.t of the interval after it. The backward field
// says where each block of B was in A, so the content now at uv came from uv + t * that vector.
// Pixels that did not change from A to B, such as HUD text over a moving scene, stay as they are.
kernel void extrapolate(texture2d<float, access::sample> b [[texture(1)]],
                        texture2d<float, access::sample> backward [[texture(3)]],
                        texture2d<float, access::write> out [[texture(4)]], texture2d<float, access::sample> lumaA [[texture(5)]],
                        texture2d<float, access::sample> lumaB [[texture(6)]], constant Phase &phase [[buffer(0)]],
                        constant float2 &lumaSize [[buffer(1)]], constant uint &hold [[buffer(2)]],
                        uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height())
        return;
    float2 uv = (float2(gid) + 0.5f) / float2(out.get_width(), out.get_height());
    float4 color = b.sample(linearSampler, uv);
    bool still = true;
    for (int j = 0; j < 9 && still; ++j) {
        float2 p = uv + float2(j % 3 - 1, j / 3 - 1) / lumaSize;
        still = abs(lumaA.sample(linearSampler, p, level(0)).r - lumaB.sample(linearSampler, p, level(0)).r) * phase.lumaScale < 0.008f;
    }
    if (!hold && !still) {
        float2 gridSize = float2(backward.get_width(), backward.get_height()) * fineTile;
        float2 gridUV = uv * lumaSize / gridSize;
        float t = phase.t;
        float2 r0 = backward.sample(linearSampler, gridUV).xy;
        float2 cell = gridUV + r0 * t / gridSize;
        float3 r = backward.sample(linearSampler, cell).xyz;
        // Where neighbouring blocks move differently, take the vector that carries B's pixel back
        // onto the same content in A.
        float2 step = 1 / float2(backward.get_width(), backward.get_height());
        float bestCost = -1;
        for (int i = 1; i < 5; ++i) {
            float3 v = backward.sample(nearestSampler, cell + trajectoryTaps[i] * step).xyz;
            if (distance(v.xy, r.xy) < 1.5f) continue;
            if (bestCost < 0)
                bestCost = trajectoryError(lumaA, lumaB, uv + r.xy * t / lumaSize, -r.xy, 1, lumaSize) * phase.lumaScale;
            float cost = trajectoryError(lumaA, lumaB, uv + v.xy * t / lumaSize, -v.xy, 1, lumaSize) * phase.lumaScale + 0.01f;
            if (cost < bestCost) {
                bestCost = cost;
                r = v;
            }
        }
        if (r.z <= 0.09f)
            color = samplePicture(b, uv + r.xy * t / lumaSize, lumaSize);
    }
    if (phase.quantum > 0)
        color = round(color / phase.quantum) * phase.quantum;
    out.write(color, gid);
}

// Mean luma difference of a 3x3 patch carried from A and B along motion v (in uv units).
float alignmentError(texture2d<float, access::sample> lumaA, texture2d<float, access::sample> lumaB, float2 uv,
                     float2 v, float t, float2 lumaSize)
{
    float sum = 0;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            float2 p = uv + float2(i, j) * 2 / lumaSize;
            sum += abs(lumaA.sample(linearSampler, p - v * t, level(0)).r - lumaB.sample(linearSampler, p + v * (1 - t), level(0)).r);
        }
    return sum / 9;
}

// Local motion from Vision's dense flow. Repeating patterns can fool it where the block
// vectors are right, so each pixel takes the block vector when it aligns the frames clearly better.
kernel void synthesizeFlow(texture2d<float, access::sample> a [[texture(0)]],
                           texture2d<float, access::sample> b [[texture(1)]],
                           texture2d<float, access::sample> blocks [[texture(2)]],
                           texture2d<float, access::write> out [[texture(4)]], texture2d<float, access::sample> lumaA [[texture(5)]],
                           texture2d<float, access::sample> lumaB [[texture(6)]], texture2d<float, access::sample> flow [[texture(7)]],
                           constant Phase &phase [[buffer(0)]], constant float2 &lumaSize [[buffer(1)]],
                           constant uint &hold [[buffer(2)]], uint2 gid [[thread_position_in_grid]])
{
    if (hold || gid.x >= out.get_width() || gid.y >= out.get_height())
        return;
    float2 uv = (float2(gid) + 0.5f) / float2(out.get_width(), out.get_height());
    // Smooth flow bleeds into still pixels beside a moving object; keep those (a HUD, text) exact.
    bool still = all(a.sample(nearestSampler, uv) == b.sample(nearestSampler, uv));
    for (int j = -1; still && j <= 1; ++j)
        for (int i = -1; still && i <= 1; ++i) {
            float2 p = uv + float2(i, j) / lumaSize;
            still = lumaA.sample(nearestSampler, p).r == lumaB.sample(nearestSampler, p).r;
        }
    if (still) {
        out.write(a.sample(nearestSampler, uv), gid);
        return;
    }
    float t = phase.t;
    // The flow is the pair before's, in pixels of the flow field and on the pixels of the frame
    // before A. Assuming steady motion, find the A pixel whose motion passes through this one at
    // time t; that motion was the flow one step further back.
    float2 scale = 1.0f / float2(flow.get_width(), flow.get_height());
    float2 v = flow.sample(linearSampler, uv).xy * scale;
    for (int i = 0; i < 2; ++i)
        v = flow.sample(linearSampler, uv - v * (t + 1)).xy * scale;
    float2 gridSize = float2(blocks.get_width(), blocks.get_height()) * fineTile;
    float2 gridUV = uv * lumaSize / gridSize;
    float2 f0 = blocks.sample(nearestSampler, gridUV).xy;
    float2 vb = blocks.sample(nearestSampler, gridUV - f0 * t / gridSize).xy / lumaSize;
    float errFlow = alignmentError(lumaA, lumaB, uv, v, t, lumaSize);
    float errBlock = alignmentError(lumaA, lumaB, uv, vb, t, lumaSize);
    // The flow is a pair old: where it parts from the fresh block vector, it must align clearly better.
    float apart = smoothstep(8.0f, 24.0f, length((v - vb) * lumaSize));
    float useBlock = smoothstep(mix(1.2f, 0.6f, apart), mix(2.0f, 0.9f, apart),
                                (errFlow + 0.004f / phase.lumaScale) / (errBlock + 0.004f / phase.lumaScale));
    float4 viaFlow = mix(samplePicture(a, uv - v * t, lumaSize), samplePicture(b, uv + v * (1 - t), lumaSize), t);
    float4 viaBlock = mix(samplePicture(a, uv - vb * t, lumaSize), samplePicture(b, uv + vb * (1 - t), lumaSize), t);
    float4 color = mix(viaFlow, viaBlock, useBlock);
    if (phase.quantum > 0)
        color = round(color / phase.quantum) * phase.quantum;
    out.write(color, gid);
}

// Score an intact camera translation across the view. Clipping the contribution of
// each patch limits the influence of independently moving subjects and the HUD.
float panError(texture2d<float, access::sample> a, texture2d<float, access::sample> b,
               float2 size, float2 delta, float lod, float scale)
{
    float sum = 0;
    for (int j = 0; j < 63; ++j) {
        float2 uv = (float2(j % 9, j / 9) + 0.5f) / float2(9, 7);
        float2 shift = 0.5f * delta / size;
        float difference = abs(a.sample(linearSampler, uv - shift, level(lod)).r
                               - b.sample(linearSampler, uv + shift, level(lod)).r) * scale;
        sum += min(difference, 0.09f);
    }
    return sum / 63;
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
    threadgroup Shots shots;
    float2 size(a.get_width(), a.get_height());
    float2 uv = (float2(lane % 8, lane / 8) + 0.5f) / 8;
    clearShots(shots, lane);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    sampleShots(shots, lane, a, b, scale);
    float3 flow = 0;
    if (!blend) {
        flow = searchMotion(a, b, uv * size, size, scale, 8, 0);
        if (flow.z > 0.035f || max(abs(flow.x), abs(flow.y)) >= 14) {
            float3 wide = searchMotion(a, b, uv * size, size, scale, 32, 0);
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
    threadgroup float2 seed;
    threadgroup uint needsSearch;
    if (lane == 0) {
        uint winner = 0;
        float change = 0;
        for (uint j = 0; j < 64; ++j) {
            if (votes[j] > votes[winner]) winner = j;
            change += samples[j].w;
        }
        bool cut = (change / 64 > 0.20f || newShot(shots)) && votes[winner] < 32;
        float2 pan = votes[winner] >= 32 ? samples[winner].xy : float2(0);
        result = float4(pan, blend && !cut ? 1.0f : 0.0f, 0);
        needsSearch = !blend && votes[winner] < 32 && !cut;
        seed = 0;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (!needsSearch) return;

    // A turn with parallax produces different local vectors even when the camera
    // motion is clear. Search the whole image at successively finer resolutions.
    for (int step = min(size.x, size.y) >= 600 ? 32 : 16; step >= 1; step /= 2) {
        float2 candidate = seed + float2(int(lane % 8) - 4, int(lane / 8) - 4) * step;
        float lod = clamp(log2(float(step)), 1.0f, 4.0f);
        samples[lane] = float4(candidate, panError(a, b, size, candidate, lod, scale), 0);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (lane == 0) {
            uint best = 36; // The current seed.
            for (uint j = 0; j < 64; ++j)
                if (samples[j].z + 0.0001f < samples[best].z) best = j;
            seed = samples[best].xy;
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }

    // Validate on a separate grid. Require broad support and a measurable
    // improvement over holding the image, especially on cuts and locked cameras.
    float2 delta = seed / size;
    float2 aligned = uv + delta;
    float before = a.sample(linearSampler, uv, level(2)).r;
    float held = min(abs(before - b.sample(linearSampler, uv, level(2)).r) * scale, 0.12f);
    float warped = min(abs(before - b.sample(linearSampler, aligned, level(2)).r) * scale, 0.12f);
    bool inView = all(aligned > 0) && all(aligned < 1);
    samples[lane] = inView ? float4(held, warped, held > warped + 0.003f, warped > held + 0.003f) : float4(0);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lane == 0) {
        float4 sums = 0;
        for (uint j = 0; j < 64; ++j) sums += samples[j];
        if (sums.y < sums.x * 0.80f && sums.z >= 20 && sums.z > 1.5f * sums.w)
            result = float4(seed, 0, 0);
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
