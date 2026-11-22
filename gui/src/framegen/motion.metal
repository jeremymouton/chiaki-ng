#include <metal_stdlib>
using namespace metal;

constexpr sampler linearSampler(coord::normalized, address::clamp_to_edge, filter::linear, mip_filter::nearest);
constant int tile = 16;

kernel void estimate(texture2d<float, access::sample> reference [[texture(0)]],
                     texture2d<float, access::sample> other [[texture(1)]],
                     texture2d<float, access::write> field [[texture(2)]],
                     constant float &lumaScale [[buffer(0)]], uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= field.get_width() || gid.y >= field.get_height()) return;
    float2 size(reference.get_width(), reference.get_height());
    float2 center = (float2(gid) + 0.5f) * tile;
    float2 flow = 0;
    float residual = 0;
    // Coarse mip levels disambiguate fast pans. The finer levels refine the same displacement.
    for (int step = 8; step >= 1; step /= 2) {
        float lod = step >= 4 ? 2 : step == 2 ? 1 : 0;
        float samples[9];
        for (int j = 0; j < 9; j++) {
            float2 p = center + float2(j % 3 - 1, j / 3 - 1) * 5;
            samples[j] = reference.sample(linearSampler, p / size, level(lod)).r * lumaScale;
        }
        float best = 1.e5f;
        float2 bestFlow = flow;
        for (int k = 0; k < 9; k++) {
            float2 candidate = flow + float2(k % 3 - 1, k / 3 - 1) * step;
            float error = 0;
            for (int j = 0; j < 9; j++) {
                float2 p = center + float2(j % 3 - 1, j / 3 - 1) * 5 + candidate;
                error += abs(samples[j] - other.sample(linearSampler, p / size, level(lod)).r * lumaScale);
            }
            float cost = error + length(candidate) * 0.0008f;
            if (cost < best) { best = cost; bestFlow = candidate; residual = error / 9; }
        }
        flow = bestFlow;
    }
    field.write(float4(flow, residual, 1),gid);
}

struct Phase { float t; float quantum; };
kernel void synthesize(texture2d<float, access::sample> a [[texture(0)]],
                       texture2d<float, access::sample> b [[texture(1)]],
                       texture2d<float, access::sample> forward [[texture(2)]],
                       texture2d<float, access::sample> backward [[texture(3)]],
                       texture2d<float, access::write> out [[texture(4)]],
                       constant Phase &phase [[buffer(0)]], constant float2 &lumaSize [[buffer(1)]],
                       uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= out.get_width() || gid.y >= out.get_height()) return;
    float2 uv = (float2(gid) + 0.5f) / float2(out.get_width(),out.get_height());
    float2 gridSize = float2(forward.get_width(), forward.get_height()) * tile;
    float2 gridUV = uv * lumaSize / gridSize;
    float2 f0 = forward.sample(linearSampler, gridUV).xy;
    float2 b0 = backward.sample(linearSampler, gridUV).xy;
    float t = phase.t;
    float3 f = forward.sample(linearSampler, gridUV - f0*t/gridSize).xyz;
    float3 r = backward.sample(linearSampler, gridUV - b0*(1-t)/gridSize).xyz;
    float4 color;
    // Across a cut or a disocclusion, favor an actual endpoint over a double image.
    if (max(f.z,r.z) > 0.09f || length(f.xy+r.xy) > 5.0f) {
        color = t < 0.5f ? a.sample(linearSampler,uv) : b.sample(linearSampler,uv);
    } else {
        color = mix(a.sample(linearSampler,uv-f.xy*t/lumaSize),
                    b.sample(linearSampler,uv-r.xy*(1-t)/lumaSize),t);
    }
    if (phase.quantum > 0) color = round(color / phase.quantum) * phase.quantum;
    out.write(color,gid);
}
