const mat3 COMPOSITE_NOISE_TURN = mat3(0.00, 0.80, 0.60, -0.80, -0.36, 0.48, 0.60, -0.48, 0.64);

float rec709Luminance(vec3 color)
{
    return dot(color, vec3(0.2126, 0.7152, 0.0722));
}

float screenEdgePixels(vec2 sampleUv, vec2 pixel)
{
    return min(min(sampleUv.x / pixel.x, sampleUv.y / pixel.y),
        min((1.0 - sampleUv.x) / pixel.x, (1.0 - sampleUv.y) / pixel.y));
}

// Reverse depth to axial distance; callers retain sky rejection and ray-distance conversion.
float linearSceneDepth(float depth)
{
    return p[5].w / max(depth + p[5].z, 1e-10);
}

float reflectionProbeSide()
{
    return float(max(textureSize(reflectionProbe, 0).x / 3, 1));
}
