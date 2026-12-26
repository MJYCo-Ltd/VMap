#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D sceneHdr;
layout(set = 0, binding = 1) uniform sampler2D sceneDepth;
layout(set = 0, binding = 2, std140) uniform CompositeParameters
{
    vec4 p[30];
};
layout(set = 0, binding = 3) uniform sampler2D cityLights;
layout(set = 0, binding = 4) uniform sampler3D cloudNoise;
layout(set = 0, binding = 5) uniform sampler2D oceanMask;
layout(set = 0, binding = 6) uniform sampler2D reflectionProbe;
layout(set = 0, binding = 7, std430) readonly buffer RayGeometry { vec4 rayGeometry[]; };
layout(set = 0, binding = 8, std430) readonly buffer RayInstances { vec4 rayInstances[]; };
layout(set = 0, binding = 9, std430) readonly buffer RayGeometryPage1 { vec4 rayGeometryPage1[]; };
layout(set = 0, binding = 10, std430) readonly buffer RayInstancesPage1 { vec4 rayInstancesPage1[]; };
layout(set = 0, binding = 11) uniform sampler2D cloudWeather;
layout(set = 0, binding = 12) uniform sampler2D gfsCloudCover;
layout(set = 0, binding = 13) uniform sampler2D gfsWaterWind;
layout(set = 0, binding = 14) uniform sampler2D gfsUpperWind;
layout(set = 0, binding = 15) uniform sampler2D gfsCloudEnvelope;
layout(set = 0, binding = 16) uniform sampler3D gfsCloudProfile;

const float PI = 3.14159265359;
const float SUN_RADIUS = 0.00465047;
const float ATMOSPHERE_HEIGHT = 100.0;
const vec3 RAYLEIGH = vec3(0.005802, 0.013558, 0.033100);
const float MIE_SCATTERING = 0.003996;
const float MIE_EXTINCTION = 0.004440;
const float RAYLEIGH_HEIGHT = 8.0;
const float MIE_HEIGHT = 1.2;
const float SOLAR_IRRADIANCE = 3.0;
const float CLOUD_BASE = 1.7;
const float LOW_CLOUD_TOP = 7.5;
const float CIRRUS_BASE = 9.0;
const float CLOUD_TOP = 12.5;
const float CLOUD_EXTINCTION = 0.56;
const vec3 OZONE_ABSORPTION = vec3(0.000650, 0.001881, 0.000085);

vec3 modelMaterial(float alpha)
{
    if (alpha > -1.0 || alpha < -1.9991)
        return vec3(1.0, 0.0, 0.0);
    int packedMaterial = clamp(int(round((-alpha - 1.0) * 1024.0)), 0, 1023);
    return vec3(float(packedMaterial / 32) / 31.0, float(packedMaterial % 32) / 31.0, 1.0);
}

vec4 nearestScene(vec2 sampleUv)
{
    ivec2 size = textureSize(sceneHdr, 0);
    return texelFetch(sceneHdr, clamp(ivec2(sampleUv * vec2(size)), ivec2(0), size - 1), 0);
}

vec4 screenReflection(vec3 point, vec3 normal, float footprint, float roughness);

#include "EarthCompositeCommon.glsl"
#include "EarthCompositeAtmosphere.glsl"
#include "EarthCompositeOcean.glsl"
#include "EarthCompositeGeometry.glsl"
#include "EarthCompositeProbe.glsl"
#include "EarthCompositeLighting.glsl"

void main()
{
    vec4 scene = texture(sceneHdr, uv);
    bool modelSurface = scene.a < 0.0;
    vec3 material = vec3(1.0, 0.0, 0.0);
    if (modelSurface && p[8].x > 0.001)
    {
        material = modelMaterial(nearestScene(uv).a);
        modelSurface = material.z > 0.5;
    }
    if (p[0].w < 0.5 && p[3].w < 0.5 && p[6].x < 0.5 && p[6].w < 0.5)
    {
        outColor = vec4(toneMap(scene.rgb), scene.a < 0.0 ? 1.0 : scene.a);
        return;
    }

    vec3 origin = p[0].xyz;
    vec3 forward = p[3].xyz;
    vec3 direction = normalize(forward + (2.0 * uv.x - 1.0) * p[1].xyz * p[1].w +
        (2.0 * uv.y - 1.0) * p[2].xyz * p[2].w);
    vec3 sunDirection = normalize(p[4].xyz);
    vec3 axes = vec3(p[5].x, p[5].x, p[5].y);
    float depth = texture(sceneDepth, uv).r;
    float sceneDistance = 1e20;
    if (depth > 0.0)
        sceneDistance = linearSceneDepth(depth) /
            max(dot(direction, forward), 1e-5);

    vec2 groundRoots;
    bool groundHit = intersectEllipsoid(origin, direction, axes, groundRoots) &&
        groundRoots.y > 0.0;
    float groundDistance = groundHit ? max(groundRoots.x, 0.0) : 1e20;

    // Reconstruct the visible surface itself: DEM mountains can stand above a missed ellipsoid limb.
    vec3 surfacePosition = origin;
    vec3 surfaceNormal = normalize(origin / (axes * axes));
    vec3 relativePosition = vec3(0.0);
    float surfaceHeight = 1e20;
    if (depth > 0.0)
    {
        relativePosition = direction * sceneDistance;
        surfacePosition += relativePosition;
        surfaceHeight = ellipsoidHeight(surfacePosition, axes);
        surfaceNormal = normalize(surfacePosition / (axes * axes));
    }
    float footprintX = length(dFdx(surfacePosition));
    float footprintY = length(dFdy(surfacePosition));
    float surfaceFootprint = max(footprintX, footprintY);
    float narrowFootprint = min(footprintX, footprintY);
    float oceanFootprint = 1.20 * sqrt(max(narrowFootprint * min(surfaceFootprint, 16.0 * narrowFootprint), 1e-8));
    // The ECEF sum quantizes sub-metre sea hits. Filter close waves with the
    // same camera-relative position used by their coordinates and reflections.
    float relativeFootprintX = length(dFdx(relativePosition));
    float relativeFootprintY = length(dFdy(relativePosition));
    float relativeWide = max(relativeFootprintX, relativeFootprintY);
    float relativeNarrow = min(relativeFootprintX, relativeFootprintY);
    float nearWater = p[0].w * (1.0 - smoothstep(0.05, 0.50,
        max(ellipsoidHeight(origin, axes), 0.0)));
    oceanFootprint = mix(oceanFootprint, 1.20 * sqrt(max(relativeNarrow *
        min(relativeWide, 16.0 * relativeNarrow), 1e-12)), nearWater);
    float rayCone = 2.0 * max(abs(p[1].w) * p[7].z, abs(p[2].w) * p[7].w);
    bool earthSurface = !modelSurface && depth > 0.0 && surfaceHeight >= -0.8 && surfaceHeight <= 10.5;
    float materialPeak = max(scene.r, max(scene.g, scene.b));
    float luminousMark = smoothstep(1.0, 3.0, materialPeak);
    float sunElevation = dot(surfaceNormal, sunDirection);

    // Derivatives are evaluated before surface/night branches, including across the longitude seam.
    vec2 cityUv = vec2(atan(surfaceNormal.y, surfaceNormal.x) / (2.0 * PI) + 0.5,
        0.5 - asin(clamp(surfaceNormal.z, -1.0, 1.0)) / PI);
    vec2 cityDx = dFdx(cityUv), cityDy = dFdy(cityUv);
    cityDx.x -= round(cityDx.x);
    cityDy.x -= round(cityDy.x);
    cityDx = clamp(cityDx, vec2(-0.004), vec2(0.004));
    cityDy = clamp(cityDy, vec2(-0.004), vec2(0.004));
    float water = 0.0;
    if (earthSurface && p[6].x > 0.5 && p[7].y > 0.5)
    {
        // ETOPO is a node grid: longitude has no repeated last column, latitude retains both poles.
        vec2 maskSize = vec2(textureSize(oceanMask, 0));
        vec2 maskUv = vec2(cityUv.x + 0.5 / maskSize.x,
            (cityUv.y * (maskSize.y - 1.0) + 0.5) / maskSize.y);
        water = smoothstep(0.65, 0.98, textureLod(oceanMask, maskUv, 0.0).r);
    }

    // Work in camera-relative kilometres: metre-scale contacts must not subtract two ECEF floats.
    vec3 geometryNormal = surfaceNormal;
    float geometryFootprint = surfaceFootprint;
    float materialGround = 1.0;
    bool nearGeometry = p[6].w > 0.5 && depth > 0.0 && sceneDistance < 50.0 &&
        (water < 0.98 || surfaceHeight > 0.002);
    if (nearGeometry)
    {
        vec3 worldUp = length(surfacePosition) > axes.z * 0.5 ? surfaceNormal : vec3(0.0, 0.0, 1.0);
        geometryNormal = depthNormal(relativePosition, worldUp, geometryFootprint);
        float groundSlope = smoothstep(0.45, 0.85, dot(geometryNormal, worldUp));
        // The color/depth target has no object IDs. Avoid painting close models with geographic imagery.
        materialGround = mix(groundSlope, 1.0, smoothstep(15.0, 40.0, sceneDistance));
        float localDay = smoothstep(-0.08, 0.10, dot(worldUp, sunDirection));
        float nearFade = 1.0 - smoothstep(18.0, 50.0, sceneDistance);
        if (localDay > 0.001 && luminousMark < 0.999 && geometryFootprint < 0.08)
        {
            float luminance = rec709Luminance(max(scene.rgb, vec3(0.0)));
            float visibility = contactVisibility(relativePosition, geometryNormal, sunDirection, geometryFootprint);
            float lit = smoothstep(0.015, 0.20, luminance);
            float contactStrength = 0.30 * nearFade * localDay * lit * (1.0 - luminousMark);
            scene.rgb *= 1.0 - (1.0 - visibility) * contactStrength;
            vec3 tint = localAmbientTint(relativePosition, geometryNormal, worldUp, geometryFootprint);
            float fill = 0.10 * nearFade * localDay * (1.0 - smoothstep(0.12, 0.65, luminance)) *
                (1.0 - luminousMark);
            scene.rgb += scene.rgb * tint * fill;
        }
    }

    if (modelSurface && p[8].x > 0.001 && material.y > 0.015 && material.x < 0.58 && depth > 0.0)
    {
        vec4 reflectedObject = screenReflection(relativePosition, geometryNormal,
            max(geometryFootprint, 0.0001), material.x);
        float confidence = reflectedObject.a * material.y * p[8].x;
        // Replace only the reflective share. A missed ray leaves the original split-sum IBL intact.
        vec3 chroma = max(scene.rgb, vec3(0.0)) / max(max(scene.r, max(scene.g, scene.b)), 0.03);
        vec3 tint = mix(vec3(1.0), clamp(chroma, vec3(0.15), vec3(1.0)), smoothstep(0.35, 0.90, material.y));
        scene.rgb = mix(scene.rgb, reflectedObject.rgb * tint, confidence);
    }

    if (earthSurface)
    {
        if (water > 0.001 && surfaceHeight < 0.012 && abs(surfaceHeight) < 0.45 && sceneDistance < 2000.0)
        {
            // Neutral specular water is not an emissive annotation. Keep colored/very bright marks protected.
            float colorSpread = (materialPeak - min(scene.r, min(scene.g, scene.b))) / max(materialPeak, 0.01);
            float waterMark = luminousMark * max(smoothstep(0.20, 0.55, colorSpread),
                smoothstep(0.025, 0.075, max(surfaceHeight, 0.0)));
            vec3 sea = oceanRadiance(scene.rgb, surfacePosition, surfaceNormal, -direction,
                sunDirection, axes, oceanFootprint, sceneDistance, relativePosition);
            float geometry = 1.0 - smoothstep(0.12, 0.45, abs(surfaceHeight));
            geometry *= materialGround * (1.0 - smoothstep(0.002, 0.012, max(surfaceHeight, 0.0)));
            scene.rgb = mix(scene.rgb, sea, water * geometry * (1.0 - waterMark));
            luminousMark = mix(luminousMark, waterMark, water * geometry);
        }
        // Night adaptation scales existing surface light; zero light remains black.
        float night = 1.0 - smoothstep(-0.20, 0.08, sunElevation);
        float luminance = rec709Luminance(max(scene.rgb, vec3(0.0))) *
            max(p[4].w, 0.0);
        // Cubic taper keeps the luminance response monotonic and leaves bright markings intact.
        float shadows = max(1.0 - luminance / 0.16, 0.0);
        shadows *= shadows * shadows;
        float closeGround = smoothstep(2.0, 10.0, sceneDistance) * materialGround;
        float adaptation = night * shadows * closeGround;
        scene.rgb *= mix(vec3(1.0), vec3(2.10, 2.20, 2.32), adaptation);

        if (p[6].x > 0.5)
        {
            if (p[0].w > 0.5 && sunElevation > 0.02 && luminousMark < 0.999)
            {
                float shadow = cloudSurfaceShadow(surfacePosition, sunDirection, axes, max(surfaceFootprint, 0.05));
                float directWeight = smoothstep(0.02, 0.20, sunElevation) * (1.0 - luminousMark);
                scene.rgb *= mix(1.0, 0.35 + 0.65 * shadow, directWeight);
            }
            if (p[6].z > 0.5 && night > 0.001 && luminousMark < 0.999 && closeGround > 0.001)
            {
                // A local four-tap footprint softens city edges without lifting unlit regions.
                vec2 lightTexel = 1.0 / vec2(textureSize(cityLights, 0));
                vec2 dx = length(cityDx / lightTexel) < 1.2 ? vec2(0.30 * lightTexel.x, 0.0) : 0.25 * cityDx;
                vec2 dy = length(cityDy / lightTexel) < 1.2 ? vec2(0.0, 0.30 * lightTexel.y) : 0.25 * cityDy;
                float city = 0.25 * (textureLod(cityLights, cityUv + dx + dy, 0.0).r +
                    textureLod(cityLights, cityUv - dx + dy, 0.0).r +
                    textureLod(cityLights, cityUv + dx - dy, 0.0).r +
                    textureLod(cityLights, cityUv - dx - dy, 0.0).r);
                float lights = pow(max(city - 0.035, 0.0) / 0.965, 2.65) * (1.0 - water);
                float darkness = 1.0 - smoothstep(-0.12, 0.03, sunElevation);
                scene.rgb += vec3(0.70, 0.30, 0.075) * lights * darkness * closeGround * (1.0 - luminousMark);
            }
        }
    }

    vec3 cloudRange;
    vec4 clouds = integrateClouds(origin, direction, axes, sunDirection,
        min(sceneDistance, groundDistance), rayCone, cloudRange);
    vec3 cloudAirTransmittance = vec3(1.0);
    vec3 transmittance = vec3(1.0);
    vec3 scattering = vec3(0.0);
    vec2 atmosphereRoots;
    bool atmosphereHit = intersectEllipsoid(origin, direction,
        axes + vec3(ATMOSPHERE_HEIGHT), atmosphereRoots);
    float start = max(atmosphereRoots.x, 0.0);
    float end = min(atmosphereRoots.y, min(sceneDistance, groundDistance));
    float lowDay = groundDaylight(axes, sunDirection);
    if (p[0].w > 0.5 && atmosphereHit && end > start)
    {
        float cosine = clamp(dot(direction, sunDirection), -1.0, 1.0);
        float rayleighPhase = 3.0 * (1.0 + cosine * cosine) / (16.0 * PI);
        const float g = 0.76;
        // Cornette-Shanks phase includes Mie's narrow forward-scattering lobe.
        float miePhase = 3.0 * (1.0 - g * g) * (1.0 + cosine * cosine) /
            (8.0 * PI * (2.0 + g * g) * pow(1.0 + g * g - 2.0 * g * cosine, 1.5));

        const int SAMPLE_COUNT = 20;
        float previous = start;
        for (int i = 0; i < SAMPLE_COUNT; ++i)
        {
            // Endpoint clustering resolves the thin aerosol layer from either orbit or ground.
            float fraction = float(i + 1) / float(SAMPLE_COUNT);
            fraction = fraction * fraction * (3.0 - 2.0 * fraction);
            float next = mix(start, end, fraction);
            float distance = 0.5 * (previous + next);
            float stepLength = next - previous;
            vec3 position = origin + direction * distance;
            float height = max(ellipsoidHeight(position, axes), 0.0);
            float fade = 1.0 - smoothstep(70.0, ATMOSPHERE_HEIGHT, height);
            float densityR = exp(-height / RAYLEIGH_HEIGHT) * fade;
            float densityM = exp(-height / MIE_HEIGHT) * fade * mix(1.0, 0.45, lowDay);
            float ozoneDensity = max(1.0 - abs(height - 25.0) / 15.0, 0.0);
            vec3 extinction = RAYLEIGH * densityR + MIE_EXTINCTION * densityM + OZONE_ABSORPTION * ozoneDensity;
            vec3 stepTransmittance = exp(-extinction * stepLength);
            vec3 integral = (vec3(1.0) - stepTransmittance) / max(extinction, vec3(1e-8));
            // Clear low-altitude daylight includes the diffuse blue sky from
            // repeated molecular scattering. Keep the orbital and dusk paths.
            vec3 source = (RAYLEIGH * densityR * (rayleighPhase + 0.085 * lowDay) +
                MIE_SCATTERING * densityM * miePhase) * SOLAR_IRRADIANCE;
            float cloudOcclusion = mix(1.0, clouds.a,
                smoothstep(cloudRange.x, max(cloudRange.y, cloudRange.x + 1e-4), distance));
            scattering += transmittance * source * integral * cloudOcclusion *
                sunTransmittance(position, axes, sunDirection, height);
            if (clouds.a < 0.9999 && cloudRange.z > previous)
                cloudAirTransmittance = transmittance * exp(-extinction *
                    min(stepLength, cloudRange.z - previous));
            transmittance *= stepTransmittance;
            previous = next;
        }
    }

    // Chord length is stable even inside the sub-degree solar disc.
    float solarDistance = length(direction - sunDirection);
    float solarWidth = max(1.5 * fwidth(solarDistance), SUN_RADIUS * 0.06);
    float disk = 1.0 - smoothstep(SUN_RADIUS - solarWidth, SUN_RADIUS + solarWidth, solarDistance);
    // A radiance shoulder prevents filmic compression from hardening the disc edge.
    disk *= disk;
    float halo = 0.025 * exp(-solarDistance / 0.010) + 0.0015 * exp(-solarDistance / 0.035);
    vec3 sunlight = vec3(0.0);
    if (p[3].w > 0.5 && depth == 0.0 && !groundHit)
        sunlight = vec3(1.0, 0.965, 0.90) * (40.0 * disk + halo);

    float surfaceCloudT = mix(clouds.a, max(clouds.a, 0.55), luminousMark);
    vec3 color = (scene.rgb * surfaceCloudT + sunlight * clouds.a) * transmittance +
        scattering + clouds.rgb * cloudAirTransmittance;
    // The SRGB swapchain performs the only display transfer encoding.
    outColor = vec4(toneMap(color), scene.a < 0.0 ? 1.0 : scene.a);
}
