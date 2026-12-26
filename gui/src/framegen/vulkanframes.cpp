#include "vulkanframes.h"
#include "framebufferpool.h"
#include "cadence.h"
#ifdef CHIAKI_RIFE
#include "rifeframes.h"
#endif
#include <QDebug>
#include <QScreen>
#include <libplacebo/dispatch.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/vulkan.h>
#define PL_LIBAV_IMPLEMENTATION 0
#include <libplacebo/utils/libav.h>
extern "C" {
#include <libavutil/hwcontext_vulkan.h>
}
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

// The kernels mirror motion.metal. libplacebo textures have no mip levels, so the
// luma pyramid is built explicitly and REF<n>/OTH<n> name level n of each image.
namespace {
const char* pyramidHelpers = R"(
float refL(int l, vec2 uv)
{
    if (l == 0) return textureLod(REF0, uv, 0.0).r;
    if (l == 1) return textureLod(REF1, uv, 0.0).r;
    if (l == 2) return textureLod(REF2, uv, 0.0).r;
    if (l == 3) return textureLod(REF3, uv, 0.0).r;
    return textureLod(REF4, uv, 0.0).r;
}

float othL(int l, vec2 uv)
{
    if (l == 0) return textureLod(OTH0, uv, 0.0).r;
    if (l == 1) return textureLod(OTH1, uv, 0.0).r;
    if (l == 2) return textureLod(OTH2, uv, 0.0).r;
    if (l == 3) return textureLod(OTH3, uv, 0.0).r;
    return textureLod(OTH4, uv, 0.0).r;
}

vec3 searchMotion(vec2 center, vec2 size, float lumaScale, int firstStep)
{
    vec2 flow = vec2(0.0);
    float residual = 0.0;
    for (int step = firstStep; step >= 1; step /= 2) {
        int lod = step >= 32 ? 4 : step >= 16 ? 3 : step >= 4 ? 2 : step == 2 ? 1 : 0;
        float spacing = max(5.0, float(step) * 0.5);
        float samples[9];
        for (int j = 0; j < 9; j++) {
            vec2 p = center + vec2(j % 3 - 1, j / 3 - 1) * spacing;
            samples[j] = refL(lod, p / size) * lumaScale;
        }
        float best = 1e5;
        vec2 bestFlow = flow;
        for (int k = 0; k < 10; k++) {
            vec2 candidate = k == 9 ? vec2(0.0) : flow + vec2(k % 3 - 1, k / 3 - 1) * float(step);
            float error = 0.0;
            for (int j = 0; j < 9; j++) {
                vec2 p = center + vec2(j % 3 - 1, j / 3 - 1) * spacing + candidate;
                error += abs(samples[j] - othL(lod, p / size) * lumaScale);
            }
            float cost = error + length(candidate) * 0.0008;
            if (cost < best) {
                best = cost;
                bestFlow = candidate;
                residual = error / 9.0;
            }
        }
        flow = bestFlow;
    }
    return vec3(flow, residual);
}

float matchError(vec2 center, vec2 size, vec2 displacement, float scale)
{
    float error = 0.0;
    for (int j = 0; j < 25; ++j) {
        vec2 p = center + 3.0 * vec2(j % 5 - 2, j / 5 - 2);
        error += abs(refL(0, p / size) - othL(0, (p + displacement) / size));
    }
    return error * scale / 25.0;
}
)";

const char* downsampleBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 dsize = imageSize(DST);
    if (gid.x >= dsize.x || gid.y >= dsize.y) return;
    ivec2 last = textureSize(SRC, 0) - 1;
    ivec2 p = gid * 2;
    float v = texelFetch(SRC, min(p, last), 0).r + texelFetch(SRC, min(p + ivec2(1, 0), last), 0).r
        + texelFetch(SRC, min(p + ivec2(0, 1), last), 0).r + texelFetch(SRC, min(p + ivec2(1, 1), last), 0).r;
    imageStore(DST, gid, vec4(v * 0.25));
)";

// Copies a plane between GPU images; gain brings 10-bit samples to the 16-bit range of an uploaded P010 plane.
const char* copyBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(gid, imageSize(DST)))) return;
    imageStore(DST, gid, texelFetch(SRC, gid, 0) * gain);
)";

// Match cadence.cpp's integer sample positions and high eight bits exactly.
// Truncating a normalised 10-bit value directly to 8-bit would round differently.
const char* sampleBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 grid = imageSize(DST);
    if (any(greaterThanEqual(gid, grid))) return;
    ivec2 p = (2 * gid + 1) * frameSize / (2 * grid);
    float word = round(texelFetch(SRC, p, 0).r * levels);
    imageStore(DST, gid, vec4(floor(word / divisor) / 255.0));
)";

const char* estimateBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 fsize = imageSize(FIELD);
    if (gid.x >= fsize.x || gid.y >= fsize.y) return;
    vec2 center = (vec2(gid) + 0.5) * 16.0;
    vec3 motion = searchMotion(center, lsize, lumaScale, 8);
    // Recheck fast or poorly matched blocks against a wider, independently seeded search.
    if (motion.z > 0.035 || max(abs(motion.x), abs(motion.y)) >= 14.0) {
        vec3 wider = searchMotion(center, lsize, lumaScale, 32);
        if (wider.z < motion.z) {
            float localError = matchError(center, lsize, motion.xy, lumaScale);
            float wideError = matchError(center, lsize, wider.xy, lumaScale);
            if (wideError + 0.008 < localError)
                motion = wider;
        }
    }
    imageStore(FIELD, gid, vec4(motion, 1.0));
)";

const char* propagateHeader = R"(
float contextError(vec2 center, vec2 size, float scale, float inner[9], float outer[9])
{
    float error = 0.0;
    for (int j = 0; j < 9; ++j) {
        vec2 offset = vec2(j % 3 - 1, j / 3 - 1);
        float nearValue = textureLod(OTH1, (center + 4.0 * offset) / size, 0.0).r;
        float farValue = textureLod(OTH2, (center + 18.0 * offset) / size, 0.0).r;
        error += abs(inner[j] - nearValue) * scale + 0.45 * min(abs(outer[j] - farValue) * scale, 0.12);
    }
    return error / 9.0;
}
)";

const char* propagateBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 osize = imageSize(OUT);
    if (gid.x >= osize.x || gid.y >= osize.y) return;
    vec2 size = lsize;
    vec2 center = (vec2(gid) + 0.5) * 16.0;
    ivec2 last = osize - 1;
    const ivec2 offsets[13] = ivec2[](ivec2(0), ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1),
        ivec2(-1, -1), ivec2(1, -1), ivec2(-1, 1), ivec2(1, 1), ivec2(-2, 0), ivec2(2, 0), ivec2(0, -2), ivec2(0, 2));
    vec2 candidates[13];
    float referencePatch[9];
    float surround[9];
    for (int j = 0; j < 9; ++j) {
        vec2 offset = vec2(j % 3 - 1, j / 3 - 1);
        referencePatch[j] = textureLod(REF1, (center + 4.0 * offset) / size, 0.0).r;
        surround[j] = textureLod(REF2, (center + 18.0 * offset) / size, 0.0).r;
    }
    float bestCost = 1e5;
    vec2 best = vec2(0.0);
    int count = 0;
    for (int k = 0; k < 13; ++k) {
        vec2 v = texelFetch(COARSE, clamp(gid + offsets[k], ivec2(0), last), 0).xy;
        bool seen = false;
        for (int n = 0; n < count; ++n)
            seen = seen || all(equal(candidates[n], v));
        if (seen) continue;
        candidates[count++] = v;
        float cost = contextError(center + v, size, scale, referencePatch, surround) + length(vec2(offsets[k])) * 0.0006;
        if (cost < bestCost) {
            bestCost = cost;
            best = v;
        }
    }
    if (bestCost > 0.004) {
        for (int k = 0; k < 49; ++k) {
            vec2 v = 8.0 * vec2(k % 7 - 3, k / 7 - 3);
            float cost = contextError(center + v, size, scale, referencePatch, surround);
            if (cost + 0.0002 < bestCost) {
                bestCost = cost;
                best = v;
            }
        }
    }
    for (int step = 4; step >= 1 && bestCost > 0.001; step /= 2) {
        vec2 seed = best;
        for (int k = 0; k < 9; ++k) {
            if (k == 4) continue;
            vec2 v = seed + float(step) * vec2(k % 3 - 1, k / 3 - 1);
            float cost = contextError(center + v, size, scale, referencePatch, surround);
            if (cost + 0.0002 < bestCost) {
                bestCost = cost;
                best = v;
            }
        }
    }
    imageStore(OUT, gid, vec4(best, texelFetch(COARSE, gid, 0).xy));
)";

const char* refineBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 osize = imageSize(OUT);
    if (gid.x >= osize.x || gid.y >= osize.y) return;
    vec2 center = (vec2(gid) + 0.5) * 4.0;
    vec2 size = lsize;
    ivec2 last = textureSize(COARSE, 0) - 1;
    ivec2 cell = clamp(ivec2(center) / 16, ivec2(0), last);
    const vec2 offsets[9] = vec2[](vec2(0.0), vec2(-2, 0), vec2(2, 0), vec2(0, -2), vec2(0, 2),
        vec2(-10, -5), vec2(10, 5), vec2(-5, 10), vec2(5, -10));
    float samples[9];
    for (int j = 0; j < 9; ++j)
        samples[j] = j < 5 ? textureLod(REF0, (center + offsets[j]) / size, 0.0).r
                           : textureLod(REF2, (center + offsets[j]) / size, 0.0).r;
    float bestCost = 1e5;
    vec3 best = vec3(0.0);
    const ivec2 neighbors[9] = ivec2[](ivec2(0), ivec2(0, -1), ivec2(1, -1), ivec2(-1, 0), ivec2(-1, -1),
        ivec2(1, 0), ivec2(-1, 1), ivec2(0, 1), ivec2(1, 1));
    vec2 base = texelFetch(COARSE, cell, 0).xy;
    for (int k = 0; k < 19; ++k) {
        ivec2 block = clamp(cell + neighbors[k % 9], ivec2(0), last);
        vec4 pair = texelFetch(COARSE, block, 0);
        vec2 v = k == 18 ? vec2(0.0) : k < 9 ? pair.xy : pair.zw;
        if ((k != 0 && all(equal(v, base))) || (k >= 9 && k < 18 && all(equal(v, pair.xy)))) continue;
        float local = 0.0, context = 0.0;
        for (int j = 0; j < 9; ++j) {
            float val = j < 5 ? textureLod(OTH0, (center + offsets[j] + v) / size, 0.0).r
                              : textureLod(OTH2, (center + offsets[j] + v) / size, 0.0).r;
            float error = abs(samples[j] - val) * lumaScale;
            if (j < 5)
                local += error;
            else
                context += min(error, 0.12);
        }
        local /= 5.0;
        float cost = local + 0.16 * context + length(center - (vec2(block) + 0.5) * 16.0) * 0.00025;
        if (cost < bestCost) {
            best = vec3(v, local);
            bestCost = cost;
        }
    }
    imageStore(OUT, gid, vec4(best, 1.0));
)";

// A scene cut has no in-between. Two shots of similar brightness differ little pixel by pixel, but in
// how their luma is spread; a flare within one shot can pass for a cut, which only holds a frame. The
// thresholds keep all 33 cuts of the Sintel trailer and 150 s of Tears of Steel, and hold one of 70
// pairs of fast action. Call clearShots, then sampleShots after a barrier in every lane, then newShot
// after another barrier.
const char* shotHelpers = R"(
shared int spread[32];
shared float spreadDifference[64];

void clearShots(uint lane)
{
    if (lane < 32u)
        spread[lane] = 0;
}

// Luma levels of a 32×32 grid of quarter-size texels, counted up for one picture and down for the other.
void sampleShots(uint lane, sampler2D before, sampler2D after, float lumaScale)
{
    vec2 texels = vec2(textureSize(before, 0));
    float difference = 0.0;
    for (uint i = 0u; i < 16u; ++i) {
        vec2 cell = vec2(4u * (lane % 8u) + i % 4u, 4u * (lane / 8u) + i / 4u);
        vec2 at = (floor((cell + 0.5) / 32.0 * texels) + 0.5) / texels;
        float a = textureLod(before, at, 0.0).r * lumaScale, b = textureLod(after, at, 0.0).r * lumaScale;
        difference += abs(a - b);
        atomicAdd(spread[min(int(a * 255.0 + 0.5), 255) >> 3], 1);
        atomicAdd(spread[min(int(b * 255.0 + 0.5), 255) >> 3], -1);
    }
    spreadDifference[lane] = difference;
}

bool newShot()
{
    float difference = 0.0;
    int moved = 0;
    for (uint j = 0u; j < 64u; ++j)
        difference += spreadDifference[j];
    for (uint j = 0u; j < 32u; ++j)
        moved += abs(spread[j]);
    return difference >= 1024.0 * 9.0 / 255.0 && float(moved) >= 0.28 * 1024.0;
}
)";
constexpr size_t shotMemory = 32 * sizeof(int32_t) + 64 * sizeof(float);

const char* assessHeader = R"(
shared uint rejected[64];
shared float changes[64];
)";

// A rapid turn can exceed the search range across most of the frame. Check both
// motion directions before allowing any generated phase from this pair on screen.
const char* assessBody = R"(
    uint lane = gl_LocalInvocationIndex;
    clearShots(lane);
    memoryBarrierShared();
    barrier();
    sampleShots(lane, A2, B2, scale);
    vec2 size = lsize;
    vec2 grid = vec2(textureSize(FWD, 0)) * 4.0;
    uint count = 0u;
    float change = 0.0;
    for (uint i = lane; i < 256u; i += 64u) {
        vec2 p = (vec2(i % 16u, i / 16u) + 0.5) * size / 16.0;
        vec3 f = texture(FWD, p / grid).xyz;
        vec2 mapped = p + f.xy;
        vec3 r = texture(BWD, mapped / grid).xyz;
        float original = textureLod(A1, p / size, 0.0).r;
        change += min(abs(original - textureLod(B1, p / size, 0.0).r) * scale, 0.15);
        float residual = abs(original - textureLod(B1, mapped / size, 0.0).r) * scale;
        if (any(lessThan(mapped, vec2(0.0))) || any(greaterThanEqual(mapped, size)) || length(f.xy + r.xy) > 4.0
            || residual > 0.07 || f.z > 0.06)
            count++;
    }
    rejected[lane] = count;
    changes[lane] = change;
    memoryBarrierShared();
    barrier();
    if (lane == 0u) {
        uint total = 0u;
        float totalChange = 0.0;
        for (uint i = 0u; i < 64u; ++i) {
            total += rejected[i];
            totalChange += changes[i];
        }
        // A textured moving subject can legitimately disagree over part of the screen.
        hold = ((total >= 210u && totalChange / 256.0 > 0.035) || newShot()) ? 1u : 0u;
    }
)";

const char* pictureHelpers = R"(
vec4 samplePicture(sampler2D picture, vec2 uv, vec2 lumaSize)
{
    vec2 size = vec2(textureSize(picture, 0));
    if (any(notEqual(size, lumaSize)) || any(lessThanEqual(size, vec2(1.0))))
        return textureLod(picture, uv, 0.0);
    vec2 pixel = uv * size - 0.5;
    vec2 base = floor(pixel);
    vec2 t = pixel - base;
    if (all(lessThan(min(t, 1.0 - t), vec2(0.001))))
        return texelFetch(picture, clamp(ivec2(round(pixel)), ivec2(0), ivec2(size) - 1), 0);

    // Five bilinear taps approximate a separable Catmull-Rom kernel. Bound the result
    // to the four source texels enclosing the sample to avoid ringing on text and silhouettes.
    vec2 left = -0.5 * t * (1.0 - t) * (1.0 - t);
    vec2 right = -0.5 * t * t * (1.0 - t);
    vec2 inner = 1.0 - left - right;
    vec2 weighted = (t + left - 2.0 * right) / inner;
    vec2 inside = (base + 0.5 + weighted) / size;
    vec2 low = (base - 0.5) / size, high = (base + 2.5) / size;
    float mid = textureLod(picture, inside, 0.0).r;
    float value = mid + left.x * inner.y * (textureLod(picture, vec2(low.x, inside.y), 0.0).r - mid)
        + right.x * inner.y * (textureLod(picture, vec2(high.x, inside.y), 0.0).r - mid)
        + left.y * inner.x * (textureLod(picture, vec2(inside.x, low.y), 0.0).r - mid)
        + right.y * inner.x * (textureLod(picture, vec2(inside.x, high.y), 0.0).r - mid);
    vec4 taps = textureGather(picture, uv, 0);
    return vec4(clamp(value, min(min(taps.x, taps.y), min(taps.z, taps.w)), max(max(taps.x, taps.y), max(taps.z, taps.w))),
        0.0, 0.0, 1.0);
}
)";

// Mirrors trajectoryError and pixelMotion in motion.metal. Needs LA0, LB0, lsize and lumaScale.
const char* motionHelpers = R"(
const vec2 trajectoryTaps[5] = vec2[](vec2(0.0), vec2(1, 0), vec2(-1, 0), vec2(0, 1), vec2(0, -1));

float trajectoryError(vec2 uv, vec2 v, float t)
{
    float error = 0.0;
    for (int i = 0; i < 5; ++i) {
        vec2 p = uv + trajectoryTaps[i] / lsize;
        error += abs(textureLod(LA0, p - v * t / lsize, 0.0).r - textureLod(LB0, p + v * (1.0 - t) / lsize, 0.0).r);
    }
    return error;
}

vec3 pixelMotion(sampler2D field, vec2 cell, vec2 uv, float t, float direction)
{
    vec2 step = 1.0 / vec2(textureSize(field, 0));
    vec3 own = texture(field, cell).xyz;
    vec3 best = own;
    float bestCost = -1.0;
    for (int i = 1; i < 5; ++i) {
        vec3 v = texture(field, cell + trajectoryTaps[i] * step).xyz;
        if (distance(v.xy, own.xy) < 1.5 || v.z + 0.015 >= own.z) continue;
        if (bestCost < 0.0)
            bestCost = trajectoryError(uv, direction * own.xy, t) * lumaScale;
        float cost = trajectoryError(uv, direction * v.xy, t) * lumaScale + 0.01;
        if (cost < bestCost) {
            bestCost = cost;
            best = v;
        }
    }
    return best;
}
)";

const char* synthesizeBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 osize = imageSize(OUT);
    if (gid.x >= osize.x || gid.y >= osize.y) return;
    if (hold != 0u) {
        imageStore(OUT, gid, phaseT < 0.5 ? texelFetch(PA, gid, 0) : texelFetch(PB, gid, 0));
        return;
    }
    vec2 uv = (vec2(gid) + 0.5) / vec2(osize);
    vec2 gridSize = vec2(textureSize(FWD, 0)) * 4.0;
    vec2 gridUV = uv * lsize / gridSize;
    float t = phaseT;
    vec2 f0 = texture(FWD, gridUV).xy;
    vec2 r0 = texture(BWD, gridUV).xy;
    vec3 f = texture(FWD, gridUV - f0 * t / gridSize).xyz;
    vec3 r = texture(BWD, gridUV - r0 * (1.0 - t) / gridSize).xyz;
    if (length(f.xy + r.xy) > 1.0) {
        f = pixelMotion(FWD, gridUV - f0 * t / gridSize, uv, t, 1.0);
        r = pixelMotion(BWD, gridUV - r0 * (1.0 - t) / gridSize, uv, t, -1.0);
    }
    vec4 color;
    // If neither source matches, preserve a real frame at a scene change.
    if (min(f.z, r.z) > 0.09) {
        color = t < 0.5 ? textureLod(PA, uv, 0.0) : textureLod(PB, uv, 0.0);
    } else {
        vec2 sourceA = gridUV - f.xy * t / gridSize;
        vec2 sourceB = gridUV - r.xy * (1.0 - t) / gridSize;
        vec4 ca = samplePicture(PA, uv - f.xy * t / lsize, lsize);
        vec4 cb = samplePicture(PB, uv - r.xy * (1.0 - t) / lsize, lsize);
        if (length(f.xy + r.xy) <= 1.0) {
            // Preserve fine texture when two apparently consistent vectors land on
            // different detail. Use the same luma decision for every color plane.
            float alignedA = textureLod(LA0, uv - f.xy * t / lsize, 0.0).r;
            float alignedB = textureLod(LB0, uv - r.xy * (1.0 - t) / lsize, 0.0).r;
            float mismatch = abs(alignedA - alignedB) * lumaScale;
            color = mismatch > 0.012 ? (t < 0.5 ? ca : cb) : mix(ca, cb, t);
        } else {
            // At an occlusion, use the source whose motion maps back to the same surface.
            vec2 fr = texture(BWD, sourceA + f.xy / gridSize).xy;
            vec2 rf = texture(FWD, sourceB + r.xy / gridSize).xy;
            float costA = length(f.xy + fr) + length(f.xy - texture(FWD, sourceA).xy) + f.z * 32.0;
            float costB = length(r.xy + rf) + length(r.xy - texture(BWD, sourceB).xy) + r.z * 32.0;
            vec2 va = f.xy / lsize, vb = -r.xy / lsize;
            vec2 a1 = uv - t * va, b1 = uv + (1.0 - t) * va;
            vec2 a2 = uv - t * vb, b2 = uv + (1.0 - t) * vb;
            float err1 = abs(textureLod(LA1, a1, 0.0).r - textureLod(LB1, b1, 0.0).r) * lumaScale;
            float err2 = abs(textureLod(LA1, a2, 0.0).r - textureLod(LB1, b2, 0.0).r) * lumaScale;
            float balance = clamp(costA, 0.0, 6.0) - clamp(costB, 0.0, 6.0) + 72.0 * (err1 - err2) + (2.0 * t - 1.0);
            color = mix(ca, cb, smoothstep(-0.25, 0.25, balance));
        }
    }
    if (quantum > 0.0)
        color = floor(color / quantum + 0.5) * quantum;
    imageStore(OUT, gid, color);
)";

// Mirrors extrapolate in motion.metal. Needs LA0 and LB0, the two frames' luma.
const char* extrapolateHelpers = R"(
// BWD is bound for exact block vectors; the carried position reads it bilinearly.
vec3 fieldAt(vec2 uv)
{
    ivec2 size = textureSize(BWD, 0);
    vec2 p = uv * vec2(size) - 0.5;
    ivec2 i = ivec2(floor(p));
    vec2 f = p - vec2(i);
    vec3 a = texelFetch(BWD, clamp(i, ivec2(0), size - 1), 0).xyz;
    vec3 b = texelFetch(BWD, clamp(i + ivec2(1, 0), ivec2(0), size - 1), 0).xyz;
    vec3 c = texelFetch(BWD, clamp(i + ivec2(0, 1), ivec2(0), size - 1), 0).xyz;
    vec3 d = texelFetch(BWD, clamp(i + ivec2(1, 1), ivec2(0), size - 1), 0).xyz;
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
)";
const char* extrapolateBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 osize = imageSize(OUT);
    if (gid.x >= osize.x || gid.y >= osize.y) return;
    vec2 uv = (vec2(gid) + 0.5) / vec2(osize);
    vec4 color = texelFetch(PB, gid, 0);
    bool still = true;
    for (int j = 0; j < 9 && still; ++j) {
        vec2 p = uv + vec2(j % 3 - 1, j / 3 - 1) / lsize;
        still = abs(textureLod(LA0, p, 0.0).r - textureLod(LB0, p, 0.0).r) * lumaScale < 0.008;
    }
    if (hold == 0u && !still) {
        vec2 gridSize = vec2(textureSize(BWD, 0)) * 4.0;
        vec2 gridUV = uv * lsize / gridSize;
        vec2 r0 = fieldAt(gridUV).xy;
        vec2 cell = gridUV + r0 * phaseT / gridSize;
        vec3 r = fieldAt(cell);
        vec2 step = 1.0 / vec2(textureSize(BWD, 0));
        float bestCost = -1.0;
        for (int i = 1; i < 5; ++i) {
            vec3 v = texture(BWD, cell + trajectoryTaps[i] * step).xyz;
            if (distance(v.xy, r.xy) < 1.5) continue;
            if (bestCost < 0.0)
                bestCost = trajectoryError(uv + r.xy * phaseT / lsize, -r.xy, 1.0) * lumaScale;
            float cost = trajectoryError(uv + v.xy * phaseT / lsize, -v.xy, 1.0) * lumaScale + 0.01;
            if (cost < bestCost) {
                bestCost = cost;
                r = v;
            }
        }
        if (r.z <= 0.09)
            color = samplePicture(PB, uv + r.xy * phaseT / lsize, lsize);
    }
    if (quantum > 0.0)
        color = floor(color / quantum + 0.5) * quantum;
    imageStore(OUT, gid, color);
)";

const char* cameraHeader = R"(
shared vec4 samples[64];
shared uint votes[64];
shared vec2 seed;
shared uint needsSearch;

// Score an intact camera translation across the view. Clipping the contribution of
// each patch limits the influence of independently moving subjects and the HUD.
float panError(vec2 size, vec2 delta, int lod, float scale)
{
    float sum = 0.0;
    for (int j = 0; j < 63; ++j) {
        vec2 uv = (vec2(j % 9, j / 9) + 0.5) / vec2(9.0, 7.0);
        vec2 shift = 0.5 * delta / size;
        float difference = abs(refL(lod, uv - shift) - othL(lod, uv + shift)) * scale;
        sum += min(difference, 0.09);
    }
    return sum / 63.0;
}
)";

// One 8×8 group samples the whole image. A camera translation needs support across
// the frame before it can move an intact source image.
const char* cameraBody = R"(
    uint lane = gl_LocalInvocationIndex;
    vec2 size = lsize;
    vec2 uv = (vec2(lane % 8u, lane / 8u) + 0.5) / 8.0;
    clearShots(lane);
    memoryBarrierShared();
    barrier();
    sampleShots(lane, REF2, OTH2, scale);
    vec3 flow = vec3(0.0);
    if (blend == 0) {
        flow = searchMotion(uv * size, size, scale, 8);
        if (flow.z > 0.035 || max(abs(flow.x), abs(flow.y)) >= 14.0) {
            vec3 wide = searchMotion(uv * size, size, scale, 32);
            if (wide.z + 0.004 < flow.z)
                flow = wide;
        }
    }
    float difference = abs(refL(4, uv) - othL(4, uv)) * scale;
    samples[lane] = vec4(flow, difference);
    memoryBarrierShared();
    barrier();
    uint support = 0u;
    if (blend == 0 && flow.z < 0.045) {
        for (uint j = 0u; j < 64u; ++j)
            if (samples[j].z < 0.045 && distance(flow.xy, samples[j].xy) <= 1.0)
                support++;
    }
    votes[lane] = support;
    memoryBarrierShared();
    barrier();
    if (lane == 0u) {
        uint winner = 0u;
        float change = 0.0;
        for (uint j = 0u; j < 64u; ++j) {
            if (votes[j] > votes[winner]) winner = j;
            change += samples[j].w;
        }
        bool cut = (change / 64.0 > 0.20 || newShot()) && votes[winner] < 32u;
        vec2 pan = votes[winner] >= 32u ? samples[winner].xy : vec2(0.0);
        result = vec4(pan, (blend != 0 && !cut) ? 1.0 : 0.0, 0.0);
        needsSearch = (blend == 0 && votes[winner] < 32u && !cut) ? 1u : 0u;
        seed = vec2(0.0);
    }
    memoryBarrierShared();
    barrier();
    if (needsSearch == 0u) return;

    // A turn with parallax produces different local vectors even when the camera
    // motion is clear. Search the whole image at successively finer resolutions.
    for (int step = min(size.x, size.y) >= 600.0 ? 32 : 16; step >= 1; step /= 2) {
        vec2 candidate = seed + vec2(int(lane % 8u) - 4, int(lane / 8u) - 4) * float(step);
        int lod = int(clamp(log2(float(step)), 1.0, 4.0));
        samples[lane] = vec4(candidate, panError(size, candidate, lod, scale), 0.0);
        memoryBarrierShared();
        barrier();
        if (lane == 0u) {
            uint best = 36u; // The current seed.
            for (uint j = 0u; j < 64u; ++j)
                if (samples[j].z + 0.0001 < samples[best].z) best = j;
            seed = samples[best].xy;
        }
        memoryBarrierShared();
        barrier();
    }

    // Validate on a separate grid. Require broad support and a measurable
    // improvement over holding the image, especially on cuts and locked cameras.
    vec2 delta = seed / size;
    vec2 aligned = uv + delta;
    float before = refL(2, uv);
    float held = min(abs(before - othL(2, uv)) * scale, 0.12);
    float warped = min(abs(before - othL(2, aligned)) * scale, 0.12);
    bool inView = all(greaterThan(aligned, vec2(0.0))) && all(lessThan(aligned, vec2(1.0)));
    samples[lane] = inView ? vec4(held, warped, held > warped + 0.003 ? 1.0 : 0.0, warped > held + 0.003 ? 1.0 : 0.0)
                           : vec4(0.0);
    memoryBarrierShared();
    barrier();
    if (lane == 0u) {
        vec4 sums = vec4(0.0);
        for (uint j = 0u; j < 64u; ++j)
            sums += samples[j];
        if (sums.y < sums.x * 0.80 && sums.z >= 20.0 && sums.z > 1.5 * sums.w)
            result = vec4(seed, 0.0, 0.0);
    }
)";

const char* wholeFrameBody = R"(
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    ivec2 osize = imageSize(OUT);
    if (gid.x >= osize.x || gid.y >= osize.y) return;
    vec2 uv = (vec2(gid) + 0.5) / vec2(osize);
    vec4 color;
    if (motion.z > 0.0) {
        color = mix(texelFetch(PA, gid, 0), texelFetch(PB, gid, 0), phaseT);
    } else {
        vec2 delta = motion.xy / lsize;
        vec2 fromA = uv - phaseT * delta;
        vec2 fromB = uv + (1.0 - phaseT) * delta;
        bool useA = phaseT < 0.5;
        if (any(lessThan(fromA, vec2(0.0))) || any(greaterThan(fromA, vec2(1.0)))) useA = false;
        else if (any(lessThan(fromB, vec2(0.0))) || any(greaterThan(fromB, vec2(1.0)))) useA = true;
        color = useA ? samplePicture(PA, fromA, lsize) : samplePicture(PB, fromB, lsize);
    }
    if (quantum > 0.0)
        color = floor(color / quantum + 0.5) * quantum;
    imageStore(OUT, gid, color);
)";

constexpr int levels = 5;

struct Plane {
    pl_fmt format;
    int width, height, bytesPerPixel;
};

struct Layout {
    std::array<Plane, 3> planes {};
    int count = 0;
    float lumaScale = 1, quantum = 0;
};

// The layout of the picture itself: a Vulkan frame's software format, or the frame's own.
AVPixelFormat pictureFormat(const AVFrame* f)
{
    if (f->format != AV_PIX_FMT_VULKAN)
        return AVPixelFormat(f->format);
    return f->hw_frames_ctx ? reinterpret_cast<const AVHWFramesContext*>(f->hw_frames_ctx->data)->sw_format : AV_PIX_FMT_NONE;
}

// Mirrors the Metal layout: P010 keeps ten bits at the top of each word, planar 10-bit at the bottom.
bool describe(pl_gpu gpu, const AVFrame* f, Layout& layout)
{
    const AVPixelFormat format = pictureFormat(f);
    const bool p010 = format == AV_PIX_FMT_P010LE, planar10 = format == AV_PIX_FMT_YUV420P10LE;
    const bool wide = p010 || planar10, packed = p010 || format == AV_PIX_FMT_NV12;
    layout.count = packed ? 2 : 3;
    layout.lumaScale = planar10 ? 65535.f / 1023.f : 1.f;
    layout.quantum = p010 ? 64.f / 65535.f : 0.f;
    for (int i = 0; i < layout.count; ++i) {
        const bool rg = packed && i;
        const char* name = wide ? (rg ? "rg16" : "r16") : (rg ? "rg8" : "r8");
        pl_fmt format = pl_find_named_fmt(gpu, name);
        if (!format)
            return false;
        layout.planes[i] = { format, i ? (f->width + 1) / 2 : f->width, i ? (f->height + 1) / 2 : f->height,
                             (wide ? 2 : 1) * (rg ? 2 : 1) };
    }
    return true;
}

// Compute shaders and the formats every pass reads and writes.
bool runsOn(pl_gpu gpu)
{
    if (!gpu->glsl.compute)
        return false;
    const auto needed = pl_fmt_caps(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_LINEAR | PL_FMT_CAP_STORABLE);
    for (const char* name : { "r8", "rg8", "r16", "rg16", "rgba16f" }) {
        pl_fmt format = pl_find_named_fmt(gpu, name);
        if (!format || (format->caps & needed) != needed)
            return false;
    }
    return true;
}

pl_shader_desc sampled(const char* name, pl_tex tex, bool linear = true)
{
    pl_shader_desc d {};
    d.desc.name = name;
    d.desc.type = PL_DESC_SAMPLED_TEX;
    d.binding.object = tex;
    d.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    d.binding.sample_mode = linear ? PL_TEX_SAMPLE_LINEAR : PL_TEX_SAMPLE_NEAREST;
    return d;
}

pl_shader_desc image(const char* name, pl_tex tex)
{
    pl_shader_desc d {};
    d.desc.name = name;
    d.desc.type = PL_DESC_STORAGE_IMG;
    d.desc.access = PL_DESC_ACCESS_WRITEONLY;
    d.binding.object = tex;
    return d;
}

pl_shader_desc buffer(const char* name, pl_buf buf, pl_buffer_var* var)
{
    pl_shader_desc d {};
    d.desc.name = name;
    d.desc.type = PL_DESC_BUF_STORAGE;
    d.desc.access = PL_DESC_ACCESS_READWRITE;
    d.binding.object = buf;
    d.buffer_vars = var;
    d.num_buffer_vars = 1;
    return d;
}

template <typename T>
pl_shader_var variable(pl_var var, const T* data)
{
    pl_shader_var v {};
    v.var = var;
    v.data = data;
    v.dynamic = true;
    return v;
}

void quiet(void*, pl_log_level level, const char* message)
{
    if (level <= PL_LOG_ERR)
        qWarning() << "Frame interpolation:" << message;
}

// One device and shader cache serve every instance, so the kernels compile once per process.
struct Context {
    pl_log log = nullptr;
    pl_vulkan vk = nullptr;
    pl_dispatch dispatch = nullptr;
    std::mutex lock;

    Context()
    {
        pl_log_params logParams {};
        logParams.log_cb = quiet;
        logParams.log_level = PL_LOG_ERR;
        log = pl_log_create(PL_API_VER, &logParams);
        vk = pl_vulkan_create(log, &pl_vulkan_default_params);
        if (vk && vk->gpu->glsl.compute)
            dispatch = pl_dispatch_create(log, vk->gpu);
    }
    ~Context()
    {
        pl_dispatch_destroy(&dispatch);
        pl_vulkan_destroy(&vk);
        pl_log_destroy(&log);
    }
};

Context& context()
{
    static Context shared;
    return shared;
}
}

struct VulkanFrames::Impl {
    FrameBufferPool readbackPool;
    pl_gpu gpu = nullptr;
    pl_dispatch dispatch = nullptr;
    // The window's device, shared with the decoder and renderer, so frames never leave the GPU.
    pl_vulkan shared = nullptr;
    pl_dispatch sharedDispatch = nullptr;
    pl_tex source[2][3] {}, pyramid[2][levels - 1] {}, coarse[2] {}, coherent[2] {}, fine[2] {}, output[7][3] {};
    pl_tex mapping[4] {};
    pl_tex samples = nullptr;
    // The newer frame of the last pair, whose textures serve as the older frame of the next one.
    std::weak_ptr<AVFrame> lastCurrent;
    AVBufferRef* outputFrames = nullptr;
    pl_buf decision = nullptr;
    std::atomic<const char*> interpolator = nullptr;
    bool neural = true;
#ifdef CHIAKI_RIFE
    // Bundled RIFE models, best picture first. Each multiplier uses the best one that delivers
    // its frames on time.
    struct Model {
        const char* directory;
        const char* name;
        std::shared_ptr<RifeFrames> rife;
        bool unavailable = false;
        int runs = 0, width = 0, height = 0;
        double frameSeconds = 0;
        std::array<int, 9> overruns {}, fallbacks {};
        std::array<std::chrono::steady_clock::time_point, 9> retryAfter {};
    };
    std::array<Model, 2> models { Model { "rife-v4.15", "RIFE 4.15" }, Model { "rife-v4.3", "RIFE 4.3" } };
    std::vector<VideoFrameRef> rife(const VideoFrameRef& previous, const VideoFrameRef& current, int multiplier,
                                    double frameBudget, const GeneratedFrameReady& ready);
#endif

    ~Impl()
    {
        if (gpu) {
            for (auto& images : source)
                for (auto& t : images) pl_tex_destroy(gpu, &t);
            for (auto& images : pyramid)
                for (auto& t : images) pl_tex_destroy(gpu, &t);
            for (int n = 0; n < 2; ++n) {
                pl_tex_destroy(gpu, &coarse[n]);
                pl_tex_destroy(gpu, &coherent[n]);
                pl_tex_destroy(gpu, &fine[n]);
            }
            for (auto& planes : output)
                for (auto& t : planes) pl_tex_destroy(gpu, &t);
            for (auto& t : mapping) pl_tex_destroy(gpu, &t);
            pl_tex_destroy(gpu, &samples);
            pl_buf_destroy(gpu, &decision);
        }
        pl_dispatch_destroy(&sharedDispatch);
        av_buffer_unref(&outputFrames);
    }

    bool prepare()
    {
        if (shared) {
            if (!sharedDispatch && shared->gpu->glsl.compute)
                sharedDispatch = pl_dispatch_create(context().log, shared->gpu);
            dispatch = sharedDispatch;
            gpu = dispatch ? shared->gpu : nullptr;
            return dispatch;
        }
        const auto& own = context();
        dispatch = own.dispatch;
        gpu = dispatch ? own.vk->gpu : nullptr;
        return dispatch;
    }

    bool texture(pl_tex& tex, int w, int h, pl_fmt format, bool upload, bool download)
    {
        pl_tex_params params {};
        params.w = w;
        params.h = h;
        params.format = format;
        params.sampleable = true;
        params.storable = !upload;
        params.host_writable = upload;
        params.host_readable = download;
        return pl_tex_recreate(gpu, &tex, &params);
    }

    bool run(const char* header, const char* body, const std::vector<pl_shader_desc>& descriptors,
             const std::vector<pl_shader_var>& variables, int width, int height, size_t shmem = 0)
    {
        pl_shader sh = pl_dispatch_begin(dispatch);
        pl_custom_shader params {};
        params.header = header;
        params.body = body;
        params.input = PL_SHADER_SIG_NONE;
        params.output = PL_SHADER_SIG_NONE;
        params.descriptors = descriptors.data();
        params.num_descriptors = int(descriptors.size());
        params.variables = variables.data();
        params.num_variables = int(variables.size());
        params.compute = true;
        params.compute_shmem = shmem;
        params.compute_group_size[0] = 8;
        params.compute_group_size[1] = 8;
        if (!pl_shader_custom(sh, &params)) {
            pl_dispatch_abort(dispatch, &sh);
            return false;
        }
        pl_dispatch_compute_params compute {};
        compute.shader = &sh;
        compute.dispatch_size[0] = (width + 7) / 8;
        compute.dispatch_size[1] = (height + 7) / 8;
        compute.dispatch_size[2] = 1;
        return pl_dispatch_compute(dispatch, &compute);
    }

    pl_tex level(int which, int n) { return n ? pyramid[which][n - 1] : source[which][0]; }

    bool onThisDevice(const AVFrame* f)
    {
        const auto* frames = reinterpret_cast<const AVHWFramesContext*>(f->hw_frames_ctx->data);
        return shared && reinterpret_cast<const AVVulkanDeviceContext*>(frames->device_ctx->hwctx)->act_dev == shared->device;
    }

    // Maps a Vulkan frame and takes its images over from FFmpeg until unmap(), as the renderer does.
    bool map(const AVFrame* f, pl_frame& mapped)
    {
        pl_avframe_params params {};
        params.frame = f;
        params.tex = mapping;
        if (!pl_map_avframe_ex(gpu, &mapped, &params))
            return false;
        if (!mapped.acquire || mapped.acquire(gpu, &mapped))
            return true;
        unmap(mapped);
        return false;
    }

    void unmap(pl_frame& mapped)
    {
        if (mapped.release)
            mapped.release(gpu, &mapped);
        pl_unmap_avframe(gpu, &mapped);
    }

    bool copyPlanes(int which, const AVFrame* f, const Layout& layout)
    {
        pl_frame mapped {};
        if (!onThisDevice(f) || !map(f, mapped))
            return false;
        bool ok = mapped.num_planes == layout.count;
        for (int i = 0; ok && i < layout.count; ++i) {
            const auto& p = layout.planes[i];
            const pl_tex src = mapped.planes[i].texture;
            // A two-plane 10-bit image samples as v / 1023, an uploaded P010 word as (v << 6) / 65535.
            const float gain = src->params.format->component_depth[0] == 10 ? 1023.f * 64.f / 65535.f : 1.f;
            ok = texture(source[which][i], p.width, p.height, p.format, false, false)
                && run(nullptr, copyBody, { sampled("SRC", src, false), image("DST", source[which][i]) },
                       { variable(pl_var_float("gain"), &gain) }, p.width, p.height);
        }
        unmap(mapped);
        return ok;
    }

    bool upload(int which, const AVFrame* f, const Layout& layout)
    {
        const bool ok = f->format == AV_PIX_FMT_VULKAN ? copyPlanes(which, f, layout) : uploadPlanes(which, f, layout);
        return ok && buildPyramid(which, layout);
    }

    bool uploadPlanes(int which, const AVFrame* f, const Layout& layout)
    {
        for (int i = 0; i < layout.count; ++i) {
            const auto& p = layout.planes[i];
            if (!f->data[i] || f->linesize[i] < p.width * p.bytesPerPixel
                || !texture(source[which][i], p.width, p.height, p.format, true, false))
                return false;
            pl_tex_transfer_params transfer {};
            transfer.tex = source[which][i];
            transfer.row_pitch = size_t(f->linesize[i]);
            transfer.ptr = f->data[i];
            if (!pl_tex_upload(gpu, &transfer))
                return false;
        }
        return true;
    }

    bool buildPyramid(int which, const Layout& layout)
    {
        const auto& luma = layout.planes[0];
        for (int n = 1; n < levels; ++n) {
            if (!texture(pyramid[which][n - 1], std::max(1, luma.width >> n), std::max(1, luma.height >> n),
                    luma.format, false, false))
                return false;
            const auto dst = pyramid[which][n - 1];
            if (!run(nullptr, downsampleBody, { sampled("SRC", level(which, n - 1), false), image("DST", dst) }, {},
                    dst->params.w, dst->params.h))
                return false;
        }
        return true;
    }

    std::vector<pl_shader_desc> pyramids(int reference, int other)
    {
        static const char* refs[] = { "REF0", "REF1", "REF2", "REF3", "REF4" };
        static const char* others[] = { "OTH0", "OTH1", "OTH2", "OTH3", "OTH4" };
        std::vector<pl_shader_desc> d;
        for (int n = 0; n < levels; ++n) {
            d.push_back(sampled(refs[n], level(reference, n)));
            d.push_back(sampled(others[n], level(other, n)));
        }
        return d;
    }

    bool motionFields(const Layout& layout, int width, int height)
    {
        const pl_fmt half = pl_find_named_fmt(gpu, "rgba16f");
        const int cols = (width + 15) / 16, rows = (height + 15) / 16;
        const float lsize[2] = { float(width), float(height) };
        const auto vars = std::vector<pl_shader_var> { variable(pl_var_float("lumaScale"), &layout.lumaScale),
                                                       variable(pl_var_vec2("lsize"), lsize) };
        const auto scaleVars = std::vector<pl_shader_var> { variable(pl_var_float("scale"), &layout.lumaScale),
                                                            variable(pl_var_vec2("lsize"), lsize) };
        for (int n = 0; n < 2; ++n) {
            if (!texture(coarse[n], cols, rows, half, false, false) || !texture(coherent[n], cols, rows, half, false, false))
                return false;
            auto d = pyramids(n, 1 - n);
            d.push_back(image("FIELD", coarse[n]));
            if (!run(pyramidHelpers, estimateBody, d, vars, cols, rows))
                return false;
            if (!run(propagateHeader, propagateBody,
                    { sampled("REF1", level(n, 1)), sampled("REF2", level(n, 2)), sampled("OTH1", level(1 - n, 1)),
                      sampled("OTH2", level(1 - n, 2)), sampled("COARSE", coarse[n], false), image("OUT", coherent[n]) },
                    scaleVars, cols, rows))
                return false;
        }
        const int fineCols = (width + 3) / 4, fineRows = (height + 3) / 4;
        for (int n = 0; n < 2; ++n) {
            if (!texture(fine[n], fineCols, fineRows, half, false, false))
                return false;
            if (!run(nullptr, refineBody,
                    { sampled("REF0", level(n, 0)), sampled("REF2", level(n, 2)), sampled("OTH0", level(1 - n, 0)),
                      sampled("OTH2", level(1 - n, 2)), sampled("COARSE", coherent[n], false), image("OUT", fine[n]) },
                    vars, fineCols, fineRows))
                return false;
        }
        return true;
    }

    // A pool of Vulkan frames like the decoder's, with one image per plane so they can take
    // the generated planes as storage images.
    bool outputPool(const AVFrame* source)
    {
        const auto* sourceFrames = reinterpret_cast<const AVHWFramesContext*>(source->hw_frames_ctx->data);
        if (outputFrames) {
            const auto* frames = reinterpret_cast<const AVHWFramesContext*>(outputFrames->data);
            if (frames->device_ctx == sourceFrames->device_ctx && frames->sw_format == sourceFrames->sw_format
                && frames->width == source->width && frames->height == source->height)
                return true;
            av_buffer_unref(&outputFrames);
        }
        outputFrames = av_hwframe_ctx_alloc(sourceFrames->device_ref);
        if (!outputFrames)
            return false;
        auto* frames = reinterpret_cast<AVHWFramesContext*>(outputFrames->data);
        frames->format = AV_PIX_FMT_VULKAN;
        frames->sw_format = sourceFrames->sw_format;
        frames->width = source->width;
        frames->height = source->height;
        reinterpret_cast<AVVulkanFramesContext*>(frames->hwctx)->flags = AV_VK_FRAME_FLAG_DISABLE_MULTIPLANE;
        if (av_hwframe_ctx_init(outputFrames) < 0) {
            av_buffer_unref(&outputFrames);
            return false;
        }
        return true;
    }

    template<class Draw>
    VideoFrameRef gpuFrame(const AVFrame* source, const Layout& layout, Draw draw)
    {
        auto frame = ownVideoFrame(av_frame_alloc());
        if (!frame || !outputPool(source) || av_hwframe_get_buffer(outputFrames, frame.get(), 0) < 0
            || av_frame_copy_props(frame.get(), source) < 0)
            return {};
        pl_frame mapped {};
        if (!map(frame.get(), mapped))
            return {};
        bool ok = mapped.num_planes == layout.count;
        for (int i = 0; ok && i < layout.count; ++i) {
            const auto& p = layout.planes[i];
            const pl_tex dst = mapped.planes[i].texture;
            // Write straight to FFmpeg's image only when its rounding and extent
            // match our working texture. Keep the conversion for packed 10-bit images.
            if (dst->params.format == p.format && dst->params.storable
                && dst->params.w == p.width && dst->params.h == p.height) {
                ok = draw(i, dst);
            } else {
                const float gain = 1;
                auto& tmp = output[0][i];
                ok = texture(tmp, p.width, p.height, p.format, false, false) && draw(i, tmp)
                    && run(nullptr, copyBody, { sampled("SRC", tmp, false), image("DST", dst) },
                           { variable(pl_var_float("gain"), &gain) }, p.width, p.height);
            }
        }
        unmap(mapped);
        return ok ? frame : VideoFrameRef {};
    }

    VideoFrameRef download(const AVFrame* source, const Layout& layout, int phase)
    {
        auto frame = readbackPool.image(source);
        if (!frame)
            return {};
        for (int i = 0; i < layout.count; ++i) {
            pl_tex_transfer_params transfer {};
            transfer.tex = output[phase][i];
            transfer.row_pitch = size_t(frame->linesize[i]);
            transfer.ptr = frame->data[i];
            if (!pl_tex_download(gpu, &transfer))
                return {};
        }
        return frame;
    }
};

VulkanFrames::VulkanFrames(bool allowNeural)
    : d(std::make_unique<Impl>())
{
    d->neural = allowNeural;
}
VulkanFrames::~VulkanFrames() = default;

void VulkanFrames::useDevice(pl_vulkan vk)
{
    const bool neural = d->neural;
    d = std::make_unique<Impl>();
    d->neural = neural;
    d->shared = vk;
}

bool VulkanFrames::sampleCadence(AVFrame* frame)
{
    using namespace cadence;
    if (!accepts(frame) || frame->format != AV_PIX_FMT_VULKAN || frame->opaque_ref || !d->onThisDevice(frame)
        || !d->prepare() || !d->texture(d->samples, columns, rows, pl_find_named_fmt(d->gpu, "r8"), false, true))
        return false;
    pl_frame mapped {};
    if (!d->map(frame, mapped))
        return false;
    const pl_tex luma = mapped.num_planes == 2 ? mapped.planes[0].texture : nullptr;
    const int depth = luma ? luma->params.format->component_depth[0] : 0;
    const bool deep = pictureFormat(frame) == AV_PIX_FMT_P010LE;
    const int size[2] = { frame->width, frame->height };
    bool ok = deep ? depth == 10 || depth == 16 : depth == 8;
    if (ok) {
        const float levels = float((1 << depth) - 1), divisor = float(1 << (depth - 8));
        ok = d->run(nullptr, sampleBody, { sampled("SRC", luma, false), image("DST", d->samples) },
            { variable(pl_var_ivec2("frameSize"), size), variable(pl_var_float("levels"), &levels),
              variable(pl_var_float("divisor"), &divisor) }, columns, rows);
    }
    d->unmap(mapped);
    if (!ok)
        return false;
    auto* data = static_cast<uint8_t*>(av_malloc(columns * rows));
    if (!data)
        return false;
    pl_tex_transfer_params transfer {};
    transfer.tex = d->samples;
    transfer.ptr = data;
    if (pl_tex_download(d->gpu, &transfer))
        frame->opaque_ref = av_buffer_create(data, columns * rows, av_buffer_default_free, &samplesTag, AV_BUFFER_FLAG_READONLY);
    if (!frame->opaque_ref)
        av_free(data);
    return frame->opaque_ref != nullptr;
}

bool VulkanFrames::keepsFramesOnGpu(FrameGenerationMethod method) const
{
#ifdef CHIAKI_RIFE
    // RIFE reads its input from system memory.
    if (d->neural && method == FrameGenerationMethod::Motion)
        return false;
#endif
    return d->shared && runsOn(d->shared->gpu);
}

bool VulkanFrames::supported()
{
    static const bool ok = context().dispatch && runsOn(context().vk->gpu);
    return ok;
}

bool VulkanFrames::accepts(const AVFrame* f)
{
    if (!f || f->width <= 0 || f->width > 1920 || f->height <= 0 || f->height > 1080)
        return false;
    const AVPixelFormat format = pictureFormat(f);
    // A Vulkan frame's planes are read from their top-left corner.
    if (f->format == AV_PIX_FMT_VULKAN)
        return !f->crop_left && !f->crop_top && (format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_P010LE);
    return format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P
        || format == AV_PIX_FMT_P010LE || format == AV_PIX_FMT_YUV420P10LE;
}

int VulkanFrames::displayHz(QScreen* screen, void*)
{
    const double hz = screen ? screen->refreshRate() : 0;
    return hz > 1 ? int(std::lround(hz)) : 60;
}

const char* VulkanFrames::interpolator() const { return d->interpolator.load(); }

#ifdef CHIAKI_RIFE
std::vector<VideoFrameRef> VulkanFrames::Impl::rife(const VideoFrameRef& previous, const VideoFrameRef& current,
    int multiplier, double frameBudget, const GeneratedFrameReady& ready)
{
    using namespace std::chrono;
    for (auto& model : models) {
        const auto start = steady_clock::now();
        // A model measured far over budget would only produce another late pair.
        if (model.unavailable || start < model.retryAfter[multiplier]
            || (frameBudget > 0 && model.frameSeconds > 1.5 * frameBudget))
            continue;
        if (!model.rife && !(model.rife = RifeFrames::shared(model.directory))) {
            model.unavailable = true;
            continue;
        }
        interpolator = model.name;
        if (model.width != current->width || model.height != current->height) {
            model.width = current->width;
            model.height = current->height;
            model.runs = 0;
        }
        std::vector<VideoFrameRef> frames;
        if (!model.rife->interpolate(previous, current, multiplier, frames, ready)) {
            qWarning() << model.name << "interpolation failed";
            model.unavailable = true;
            continue;
        }
        // The first runs at a new size allocate GPU memory and say nothing about speed.
        if (++model.runs <= 2 || frames.front() == previous || frames.front() == current)
            return frames;
        const double perFrame = duration<double>(steady_clock::now() - start).count() / (multiplier - 1);
        model.frameSeconds = model.frameSeconds ? 0.75 * model.frameSeconds + 0.25 * perFrame : perFrame;
        auto& overruns = model.overruns[multiplier];
        overruns = frameBudget > 0 && perFrame > frameBudget ? overruns + 1 : 0;
        if (overruns >= 3 || (frameBudget > 0 && perFrame > 1.25 * frameBudget)) {
            overruns = 0;
            // Each retry of a model that keeps missing costs a few late pairs, so retries thin
            // out (30 s, 1, 2, 4, then every 8 minutes) instead of coming every half minute.
            const int fallbacks = std::min(model.fallbacks[multiplier]++, 4);
            model.retryAfter[multiplier] = steady_clock::now() + seconds(30 << fallbacks);
            qWarning() << model.name << "needs" << perFrame * 1000 << "ms per frame at" << multiplier
                       << "times source cadence; switching to a faster interpolator for" << (30 << fallbacks) << "s";
        }
        return frames;
    }
    return {};
}
#endif

std::vector<VideoFrameRef> VulkanFrames::interpolate(const VideoFrameRef& previous, const VideoFrameRef& current,
    int multiplier, FrameGenerationMethod method, double frameBudget, const GeneratedFrameReady& ready)
{
    d->interpolator = method == FrameGenerationMethod::Motion ? "block matching" : nullptr;
#ifdef CHIAKI_RIFE
    if (method == FrameGenerationMethod::Motion && d->neural && multiplier >= 2 && multiplier <= 8
        && RifeFrames::accepts(previous.get()) && RifeFrames::accepts(current.get())
        && previous->width == current->width && previous->height == current->height
        && previous->format == current->format && previous->colorspace == current->colorspace) {
        auto frames = d->rife(previous, current, multiplier, frameBudget, ready);
        if (!frames.empty())
            return frames;
        d->interpolator = "block matching";
    }
#endif
    Layout layout;
    std::lock_guard<std::mutex> guard(context().lock);
    if (!accepts(previous.get()) || !accepts(current.get()) || previous->width != current->width
        || previous->height != current->height || previous->format != current->format
        || pictureFormat(previous.get()) != pictureFormat(current.get()) || multiplier < 2 || multiplier > 8
        || !validFrameGenerationMethod(int(method)) || !d->prepare() || !describe(d->gpu, current.get(), layout))
        return {};
    if (d->lastCurrent.lock() == previous) {
        std::swap(d->source[0], d->source[1]);
        std::swap(d->pyramid[0], d->pyramid[1]);
    } else if (!d->upload(0, previous.get(), layout)) {
        return {};
    }
    d->lastCurrent.reset();
    if (!d->upload(1, current.get(), layout))
        return {};
    d->lastCurrent = current;

    const int width = current->width, height = current->height;
    const float lsize[2] = { float(width), float(height) };
    const bool onGpu = current->format == AV_PIX_FMT_VULKAN;
    pl_buf_params bufferParams {};
    bufferParams.size = 4 * sizeof(float);
    bufferParams.storable = true;
    bufferParams.host_readable = true;
    if (!pl_buf_recreate(d->gpu, &d->decision, &bufferParams))
        return {};
    const bool predict = method == FrameGenerationMethod::Predict;
    const bool local = method == FrameGenerationMethod::Motion || predict;
    // One buffer carries the decision: a hold flag for local motion, or the camera pan and blend flag.
    pl_var holdVar = pl_var_uint("hold"), resultVar = pl_var_vec4("result"), motionVar = pl_var_vec4("motion");
    pl_buffer_var holdLayout { holdVar, pl_std430_layout(0, &holdVar) };
    pl_buffer_var resultLayout { resultVar, pl_std430_layout(0, &resultVar) };
    pl_buffer_var motionLayout { motionVar, pl_std430_layout(0, &motionVar) };
    if (local) {
        if (!d->motionFields(layout, width, height)
            || !d->run((std::string(shotHelpers) + assessHeader).c_str(), assessBody,
                { sampled("A1", d->level(0, 1)), sampled("B1", d->level(1, 1)), sampled("A2", d->level(0, 2)),
                  sampled("B2", d->level(1, 2)), sampled("FWD", d->fine[0], false), sampled("BWD", d->fine[1], false),
                  buffer("HOLD", d->decision, &holdLayout) },
                { variable(pl_var_float("scale"), &layout.lumaScale), variable(pl_var_vec2("lsize"), lsize) }, 8, 8,
                64 * (sizeof(uint32_t) + sizeof(float)) + shotMemory))
            return {};
    } else {
        const int blend = method == FrameGenerationMethod::Blend;
        auto descriptors = d->pyramids(0, 1);
        descriptors.push_back(buffer("RESULT", d->decision, &resultLayout));
        if (!d->run((std::string(pyramidHelpers) + shotHelpers + cameraHeader).c_str(), cameraBody, descriptors,
                { variable(pl_var_float("scale"), &layout.lumaScale), variable(pl_var_vec2("lsize"), lsize),
                  variable(pl_var_int("blend"), &blend) },
                8, 8, 64 * (4 * sizeof(float) + sizeof(uint32_t)) + 2 * sizeof(float) + sizeof(uint32_t) + shotMemory))
            return {};
    }

    std::vector<VideoFrameRef> result;
    result.reserve(multiplier - 1);
    for (int k = 1; k < multiplier; ++k) {
        const float phase = float(k) / multiplier;
        const auto draw = [&](int i, pl_tex target) {
            const auto& p = layout.planes[i];
            const auto vars = std::vector<pl_shader_var> { variable(pl_var_float("phaseT"), &phase),
                                                           variable(pl_var_float("quantum"), &layout.quantum),
                                                           variable(pl_var_float("lumaScale"), &layout.lumaScale),
                                                           variable(pl_var_vec2("lsize"), lsize) };
            if (!local)
                return d->run(pictureHelpers, wholeFrameBody,
                    { sampled("PA", d->source[0][i]), sampled("PB", d->source[1][i]),
                      image("OUT", target), buffer("MOTION", d->decision, &motionLayout) },
                    vars, p.width, p.height);

            // A pass cannot bind one texture twice, and the luma plane is also the luma reference.
            static const std::string lumaPlane = std::string("#define LA0 PA\n#define LB0 PB\n") + pictureHelpers + motionHelpers;
            static const std::string chromaPlane = std::string(pictureHelpers) + motionHelpers;
            static const std::string predictLuma = lumaPlane + extrapolateHelpers;
            static const std::string predictChroma = chromaPlane + extrapolateHelpers;
            std::vector<pl_shader_desc> inputs;
            inputs.reserve(10);
            if (!predict) {
                inputs.push_back(sampled("PA", d->source[0][i]));
                inputs.push_back(sampled("FWD", d->fine[0], false));
                inputs.push_back(sampled("LA1", d->level(0, 1)));
                inputs.push_back(sampled("LB1", d->level(1, 1)));
            } else if (!i) {
                inputs.push_back(sampled("PA", d->source[0][0]));
            }
            inputs.push_back(sampled("PB", d->source[1][i]));
            inputs.push_back(sampled("BWD", d->fine[1], false));
            inputs.push_back(image("OUT", target));
            inputs.push_back(buffer("HOLD", d->decision, &holdLayout));
            if (i) {
                inputs.push_back(sampled("LA0", d->level(0, 0)));
                inputs.push_back(sampled("LB0", d->level(1, 0)));
            }
            return predict
                ? d->run(i ? predictChroma.c_str() : predictLuma.c_str(), extrapolateBody, inputs, vars, p.width, p.height)
                : d->run(i ? chromaPlane.c_str() : lumaPlane.c_str(), synthesizeBody, inputs, vars, p.width, p.height);
        };
        if (onGpu) {
            auto frame = d->gpuFrame(current.get(), layout, draw);
            if (!frame)
                return {};
            result.push_back(std::move(frame));
            // The last frame travels with the return value. The scheduler can
            // present earlier frames while the worker submits the remaining passes.
            if (ready && k + 1 < multiplier)
                ready(k, result.back());
        } else {
            for (int i = 0; i < layout.count; ++i) {
                const auto& p = layout.planes[i];
                auto& tex = d->output[k - 1][i];
                if (!d->texture(tex, p.width, p.height, p.format, false, true) || !draw(i, tex))
                    return {};
            }
        }
    }

    // On the GPU, the shader handles held pairs without a synchronous readback.
    if (onGpu)
        return result;
    float decision[4] {};
    if (!pl_buf_read(d->gpu, d->decision, 0, decision, sizeof(decision)))
        return {};
    uint32_t holdFlag;
    std::memcpy(&holdFlag, decision, sizeof(holdFlag));
    const bool hold = local ? holdFlag != 0 : decision[0] == 0 && decision[1] == 0 && decision[2] == 0;
    for (int k = 1; k < multiplier; ++k) {
        // Returning the original references lets the scheduler keep native cadence on a hold.
        if (hold) {
            result.push_back(2 * k < multiplier && !predict ? previous : current);
            continue;
        }
        auto frame = d->download(current.get(), layout, k - 1);
        if (!frame)
            return {};
        result.push_back(std::move(frame));
    }
    return result;
}
