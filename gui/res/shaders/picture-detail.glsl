//!PARAM detail_strength
//!DESC Fine detail strength
//!TYPE DYNAMIC float
//!MINIMUM 0
//!MAXIMUM 1
0.5

//!HOOK MAIN
//!BIND HOOKED
//!DESC Bounded picture detail

float luma(vec3 color)
{
    return dot(color, vec3(0.2126, 0.7152, 0.0722));
}

vec4 hook()
{
    vec4 center = HOOKED_tex(HOOKED_pos);
    float mid = luma(center.rgb);
    float left = luma(HOOKED_texOff(vec2(-1, 0)).rgb);
    float right = luma(HOOKED_texOff(vec2(1, 0)).rgb);
    float up = luma(HOOKED_texOff(vec2(0, -1)).rgb);
    float down = luma(HOOKED_texOff(vec2(0, 1)).rgb);
    float lo = min(mid, min(min(left, right), min(up, down)));
    float hi = max(mid, max(max(left, right), max(up, down)));
    float sharpened = mid + detail_strength * (mid - 0.25 * (left + right + up + down));
    // Limit overshoot at hard edges and preserve each pixel's color ratios.
    center.rgb *= mid > 0.0001 ? clamp(sharpened, lo, hi) / mid : 1.0;
    return center;
}
