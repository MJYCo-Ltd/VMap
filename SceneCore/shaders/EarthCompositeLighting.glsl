float contactSample(vec2 sampleUv, float probeZ, vec3 point, vec3 normal,
    float bias, float penumbra, float thickness)
{
    if (any(lessThan(sampleUv, p[7].zw)) || any(greaterThan(sampleUv, vec2(1.0) - p[7].zw)))
        return 0.0;
    float depth = textureLod(sceneDepth, sampleUv, 0.0).r;
    if (depth <= 0.0)
        return 0.0;
    float sampleZ = p[5].w / max(depth + p[5].z, 1e-10);
    float gap = probeZ - sampleZ;
    if (gap <= bias || gap >= thickness * 2.0)
        return 0.0;
    vec3 blocker = relativeDepthPoint(sampleUv, depth);
    float planeHeight = dot(normal, blocker - point);
    // A finite depth slab rejects distant silhouettes; the receiver plane rejects self-shadowing.
    return smoothstep(bias, bias + penumbra, planeHeight) *
        smoothstep(bias, bias + penumbra, gap) *
        (1.0 - smoothstep(thickness, thickness * 2.0, gap));
}

float contactVisibility(vec3 point, vec3 normal, vec3 sunDirection, float footprint)
{
    if (dot(normal, sunDirection) < 0.04 || footprint > 0.08)
        return 1.0;
    float distance = length(point);
    float range = clamp(distance * 0.10, 0.06, 1.0);
    float bias = max(0.00018, footprint * 0.35);
    vec3 start = point + normal * bias;
    float occlusion = 0.0;
    vec2 pixel = p[7].zw;
    float receiverEdge = min(min(uv.x / pixel.x, uv.y / pixel.y),
        min((1.0 - uv.x) / pixel.x, (1.0 - uv.y) / pixel.y));
    vec2 sunScreen = vec2(dot(sunDirection, p[1].xyz) / p[1].w,
        dot(sunDirection, p[2].xyz) / p[2].w);
    vec2 perpendicular = length(sunScreen) > 1e-5 ? normalize(vec2(-sunScreen.y, sunScreen.x)) : vec2(1.0, 0.0);
    for (int i = 0; i < 12; ++i)
    {
        float fraction = float(i + 1) / 12.0;
        float travel = range * fraction * fraction;
        vec3 probe = start + sunDirection * travel;
        float z = dot(probe, p[3].xyz);
        if (z <= p[5].w)
            break;
        vec2 sampleUv = 0.5 + 0.5 * vec2(dot(probe, p[1].xyz) / (z * p[1].w),
            dot(probe, p[2].xyz) / (z * p[2].w));
        if (any(lessThan(sampleUv, pixel)) || any(greaterThan(sampleUv, vec2(1.0) - pixel)))
            break;
        float thickness = max(0.0015, distance * 0.012 + footprint * 1.5);
        float penumbra = bias + travel * SUN_RADIUS + footprint * 0.5;
        float coverage = contactSample(sampleUv, z, point, normal, bias, penumbra, thickness);
        if (coverage <= 0.01)
            continue;
        // Filter just the first intersection across the solar cone, rather than blurring the image.
        vec2 width = perpendicular * pixel * clamp(travel * SUN_RADIUS / max(footprint, 0.0001), 0.8, 2.5);
        coverage = 0.5 * coverage + 0.25 *
            (contactSample(sampleUv - width, z, point, normal, bias, penumbra, thickness) +
             contactSample(sampleUv + width, z, point, normal, bias, penumbra, thickness));
        float edge = min(min(sampleUv.x / pixel.x, sampleUv.y / pixel.y),
            min((1.0 - sampleUv.x) / pixel.x, (1.0 - sampleUv.y) / pixel.y));
        coverage *= smoothstep(1.0, 8.0, edge) * (1.0 - 0.55 * fraction);
        occlusion = coverage;
        break;
    }
    return 1.0 - occlusion * smoothstep(1.0, 8.0, receiverEdge);
}

vec3 localAmbientTint(vec3 point, vec3 normal, vec3 up, float footprint)
{
    vec2 down = -vec2(dot(up, p[1].xyz) / p[1].w, dot(up, p[2].xyz) / p[2].w);
    down /= max(length(down), 1e-5);
    vec2 sideways = vec2(-down.y, down.x);
    vec3 ground = vec3(0.0);
    float weight = 0.0;
    float radius = clamp(length(point) * 0.025, 0.006, 0.15);
    for (int i = 0; i < 2; ++i)
    {
        vec2 offset = (down * 12.0 + sideways * (i == 0 ? -7.0 : 7.0)) * p[7].zw;
        vec2 sampleUv = uv + offset;
        if (any(lessThan(sampleUv, p[7].zw)) || any(greaterThan(sampleUv, vec2(1.0) - p[7].zw)))
            continue;
        float depth = textureLod(sceneDepth, sampleUv, 0.0).r;
        if (depth <= 0.0)
            continue;
        vec3 delta = relativeDepthPoint(sampleUv, depth) - point;
        float separation = length(delta);
        float nearby = 1.0 - smoothstep(radius * 0.5, radius, separation);
        nearby *= smoothstep(-footprint, footprint + 0.0001, -dot(delta, up));
        if (nearby > 0.001)
        {
            vec3 color = max(textureLod(sceneHdr, sampleUv, 0.0).rgb, vec3(0.0));
            color /= max(max(color.r, max(color.g, color.b)), 0.08);
            ground += nearby * color;
            weight += nearby;
        }
    }
    ground = mix(vec3(0.45, 0.34, 0.24), ground / max(weight, 1e-4), clamp(weight, 0.0, 1.0));
    float skyFacing = clamp(0.5 + 0.5 * dot(normal, up), 0.0, 1.0);
    return mix(ground, vec3(0.42, 0.62, 1.0), skyFacing);
}

vec3 toneMap(vec3 color)
{
    color = max(color * max(p[4].w, 0.0), vec3(0.0));
    // Filmic luminance shoulder preserves material hue and keeps a nonzero toe.
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float mapped = clamp((luminance * (2.51 * luminance + 0.03)) /
        (luminance * (2.43 * luminance + 0.59) + 0.14), 0.0, 1.0);
    color *= mapped / max(luminance, 1e-7);
    float peak = max(color.r, max(color.g, color.b));
    // Compress out-of-gamut highlights toward their luminance, without clipping hues.
    float desaturate = max(peak - 1.0, 0.0) / max(peak - mapped, 1e-6);
    return clamp(mix(color, vec3(mapped), desaturate), 0.0, 1.0);
}
