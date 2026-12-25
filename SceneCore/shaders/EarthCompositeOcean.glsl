vec3 oceanNoiseSlope(vec3 q)
{
    const float e = 0.35 / 64.0;
    const vec3 a = vec3(1.0, -1.0, -1.0);
    const vec3 b = vec3(-1.0, -1.0, 1.0);
    const vec3 c = vec3(-1.0, 1.0, -1.0);
    const vec3 d = vec3(1.0, 1.0, 1.0);
    // A symmetric gradient of filtered noise has no preferred row or column direction.
    return a * textureLod(cloudNoise, q + e * a, 0.0).r +
        b * textureLod(cloudNoise, q + e * b, 0.0).r +
        c * textureLod(cloudNoise, q + e * c, 0.0).r +
        d * textureLod(cloudNoise, q + e * d, 0.0).r;
}

vec3 oceanRadiance(vec3 base, vec3 position, vec3 normal, vec3 view, vec3 sunDirection,
    vec3 axes, float footprint, float distance, vec3 relativePoint)
{
    const mat3 turn = mat3(0.00, 0.80, 0.60, -0.80, -0.36, 0.48, 0.60, -0.48, 0.64);
    vec3 resolved = vec3(1.0) - smoothstep(vec3(0.20), vec3(0.90),
        vec3(footprint) / vec3(0.45, 0.090, 0.018));
    // Closed orbits in noise space retain exact date repeatability and a continuous 120s wrap.
    vec3 flow = vec3(cos(p[7].x), sin(p[7].x), sin(2.0 * p[7].x));
    vec3 gradient = vec3(0.0);
    if (resolved.x > 0.001)
    {
        vec3 coarse = turn * position / 28.8 + 0.018 * flow;
        vec3 warp = vec3(textureLod(cloudNoise, coarse + vec3(0.17), 0.0).r,
            textureLod(cloudNoise, coarse + vec3(0.43, 0.11, 0.71), 0.0).r,
            textureLod(cloudNoise, coarse + vec3(0.79, 0.61, 0.29), 0.0).r) - 0.5;
        gradient = transpose(turn) * oceanNoiseSlope(coarse + 0.035 * warp) * (0.26 * resolved.x);
        if (resolved.y > 0.001)
            gradient += oceanNoiseSlope(position / 5.76 + 0.040 * flow + 0.06 * warp) * (0.18 * resolved.y);
        if (resolved.z > 0.001)
            gradient += turn * oceanNoiseSlope(transpose(turn) * position / 1.152 +
                0.085 * flow + 0.08 * warp) * (0.085 * resolved.z);
    }
    gradient -= normal * dot(normal, gradient);
    gradient *= mix(0.45, 1.0, smoothstep(0.015, 0.25, max(dot(normal, view), 0.0)));
    vec3 waveNormal = normalize(normal - gradient);
    float nv = clamp(dot(waveNormal, view), 0.025, 1.0);
    float nl = max(dot(waveNormal, sunDirection), 0.0);
    vec3 halfVector = view + sunDirection;
    halfVector /= max(length(halfVector), 1e-5);
    float nh = clamp(dot(waveNormal, halfVector), 0.0, 1.0);
    float vh = clamp(dot(view, halfVector), 0.0, 1.0);

    // Unresolved wave slopes broaden the lobe instead of producing subpixel glitter.
    float variance = dot(vec3(0.005, 0.003, 0.001), vec3(1.0) - resolved * resolved);
    float alpha2 = 0.0065 + variance;
    float denominator = nh * nh * (alpha2 - 1.0) + 1.0;
    float distribution = alpha2 / max(PI * denominator * denominator, 1e-6);
    float masking = (2.0 * nv) / (nv + sqrt(alpha2 + (1.0 - alpha2) * nv * nv));
    masking *= (2.0 * nl) / max(nl + sqrt(alpha2 + (1.0 - alpha2) * nl * nl), 1e-5);
    float fresnelSun = 0.0204 + 0.9796 * pow(1.0 - vh, 5.0);
    float fresnelView = 0.0204 + 0.9796 * pow(1.0 - min(nv, 1.0), 5.0);
    float solarHeight = dot(normal, sunDirection);
    vec3 solarColor = sunTransmittance(position + normal * 0.02, axes, sunDirection, 0.02);
    vec3 glint = SOLAR_IRRADIANCE * solarColor * fresnelSun * distribution * masking / (4.0 * nv);
    glint *= smoothstep(-0.005, 0.015, solarHeight);

    vec3 reflection = reflect(-view, waveNormal);
    float reflectedElevation = dot(reflection, normal);
    // A soft horizon limit avoids switching between below-surface and sky environments.
    float lift = 0.5 * (sqrt(reflectedElevation * reflectedElevation + 0.0064) - reflectedElevation);
    reflection = normalize(reflection + normal * lift);
    float horizon = 1.0 - clamp(dot(reflection, normal), 0.0, 1.0);
    horizon *= horizon;
    float day = smoothstep(-0.14, 0.12, solarHeight);
    vec3 sky = mix(vec3(0.018, 0.052, 0.11), vec3(0.14, 0.21, 0.30), horizon * horizon);
    float sunset = (1.0 - smoothstep(0.02, 0.25, solarHeight)) * smoothstep(-0.15, 0.02, solarHeight);
    float towardSun = max(dot(reflection, sunDirection), 0.0);
    sky = mix(sky, vec3(0.28, 0.12, 0.050), sunset * towardSun * towardSun * horizon * horizon);
    sky = mix(vec3(0.0003, 0.0005, 0.0009), sky, day);

    float reflectedCloudWeight = smoothstep(-0.08, 0.18, reflectedElevation) *
        (1.0 - smoothstep(450.0, 850.0, distance));
    if (p[0].w > 0.5 && reflectedCloudWeight > 0.001)
    {
        vec2 cloudHit;
        if (intersectEllipsoid(position, reflection, axes + vec3(4.0), cloudHit) && cloudHit.y > 0.0)
        {
            vec3 reflectedPoint = position + reflection * cloudHit.y;
            float reflectedFootprint = max(0.05, footprint * (1.0 + cloudHit.y / max(distance, 0.5)));
            float density = cloudDensity(reflectedPoint, axes, reflectedFootprint);
            float cloudT = exp(-CLOUD_EXTINCTION * density * 4.5 / max(dot(reflection, normal), 0.20));
            float illumination = 0.45 + 0.55 * exp(-2.0 * density);
            vec3 cloudColor = mix(vec3(0.014, 0.018, 0.023), vec3(0.14, 0.18, 0.23), day) +
                solarColor * (0.35 + 0.45 * towardSun * towardSun) * illumination;
            sky = mix(sky, cloudColor, (1.0 - cloudT) * reflectedCloudWeight);
        }
    }

    // Only a visible, marked object replaces the existing sky/cloud reflection; empty sea is unchanged.
    if (p[8].x > 0.001 && distance < 3.0)
    {
        vec4 reflectedObject = screenReflection(relativePoint, waveNormal, max(footprint, 0.0001), 0.10);
        float confidence = reflectedObject.a * p[8].x * (1.0 - smoothstep(1.5, 3.0, distance));
        sky = mix(sky, reflectedObject.rgb, confidence);
        glint *= 1.0 - 0.85 * confidence;
    }

    // Retain the imagery's water color, while replacing its broad, featureless material highlight.
    float baseLuminance = dot(max(base, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
    // Transmission is independent of object coverage; SSR only replaces the Fresnel-weighted reflection.
    vec3 body = base / (1.0 + 12.0 * baseLuminance) * vec3(0.16, 0.44, 0.62);
    body += vec3(0.002, 0.012, 0.020) * day;
    vec3 water = body * (1.0 - fresnelView) + sky * fresnelView + glint;
    float replacement = 1.0 - smoothstep(600.0, 2000.0, distance);
    return mix(base, water, replacement);
}
