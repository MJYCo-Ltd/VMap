bool intersectEllipsoid(vec3 origin, vec3 direction, vec3 axes, out vec2 roots)
{
    vec3 o = origin / axes;
    vec3 d = direction / axes;
    float a = dot(d, d);
    float b = dot(o, d);
    float c = dot(o, o) - 1.0;
    float discriminant = b * b - a * c;
    if (discriminant < 0.0)
    {
        roots = vec2(-1.0);
        return false;
    }
    float s = sqrt(discriminant);
    roots = vec2(-b - s, -b + s) / a;
    return true;
}

float ellipsoidHeight(vec3 position, vec3 axes)
{
    // Distance to the radial ellipsoid surface, projected onto its normal.
    float scaledRadius = length(position / axes);
    vec3 normal = normalize(position / (axes * axes));
    return dot(position * (1.0 - 1.0 / max(scaledRadius, 1e-6)), normal);
}

float erfcScaled(float x)
{
    // erfc(x) * exp(x*x), evaluated without overflowing at a high sun.
    if (x > 3.0)
        return 0.56418958355 / (x + 0.5 / (x + 1.0 / (x + 1.5 / (x + 2.0))));
    float t = 1.0 / (1.0 + 0.3275911 * x);
    return t * (0.254829592 + t * (-0.284496736 + t *
        (1.421413741 + t * (-1.453152027 + t * 1.061405429))));
}

float solarColumn(float height, float radius, float mu, float scaleHeight)
{
    float r = radius + height;
    if (mu >= 0.0)
    {
        // Locally quadratic altitude gives the Chapman grazing optical path.
        float curvature = max(1.0 - mu * mu, 1e-5) / (2.0 * r);
        float root = sqrt(curvature / scaleHeight);
        float x = mu / (2.0 * scaleHeight * root);
        return exp(-height / scaleHeight) * 0.88622692545 / root * erfcScaled(x);
    }

    // At sunset expand about the true tangent, rather than the observer.
    float tangentRadius = max(radius, r * sqrt(max(1.0 - mu * mu, 0.0)));
    float x = -r * mu / sqrt(2.0 * tangentRadius * scaleHeight);
    float tangentDensity = exp(-(tangentRadius - radius) / scaleHeight);
    return tangentDensity * sqrt(0.5 * PI * tangentRadius * scaleHeight) *
        (2.0 - exp(-x * x) * erfcScaled(x));
}

vec3 sunTransmittance(vec3 position, vec3 axes, vec3 sunDirection, float height)
{
    vec3 q = position / axes;
    float scaledRadius = length(q);
    float muScaled = dot(q / scaledRadius, normalize(sunDirection / axes));
    float horizon = -sqrt(max(0.0, 1.0 - 1.0 / (scaledRadius * scaledRadius)));
    float penumbra = SUN_RADIUS * sqrt(max(1.0 - horizon * horizon, 0.0));
    float visibility = smoothstep(horizon - penumbra, horizon + penumbra, muScaled);
    if (visibility <= 0.0)
        return vec3(0.0);

    vec3 normal = normalize(position / (axes * axes));
    float mu = dot(normal, sunDirection);
    float radius = length(position) - height;
    float rayleighColumn = solarColumn(height, radius, mu, RAYLEIGH_HEIGHT);
    float mieColumn = solarColumn(height, radius, mu, MIE_HEIGHT);
    // Chappuis absorption through the broad ozone layer enriches the warm/cool twilight transition.
    float ozoneAbove = clamp((40.0 - height) / 15.0, 0.0, 1.0);
    float ozoneColumn = 15.0 * ozoneAbove * ozoneAbove / sqrt(mu * mu + 0.008);
    return visibility * exp(-RAYLEIGH * rayleighColumn - MIE_EXTINCTION * mieColumn -
        OZONE_ABSORPTION * ozoneColumn);
}

float cloudDensity(vec3 position, vec3 axes, float footprint)
{
    float height = ellipsoidHeight(position, axes);
    if (height <= CLOUD_BASE || height >= CLOUD_TOP || (height > LOW_CLOUD_TOP && height < CIRRUS_BASE))
        return 0.0;
    vec3 normal = normalize(position / (axes * axes));
    float latitude = normal.z;
    float wind = p[6].y + 0.12 * (1.0 - latitude * latitude) * sin(2.0 * p[6].y + 6.0 * latitude) +
        0.10 * sin(9.0 * latitude + p[6].y);
    float c = cos(wind), s = sin(wind);
    vec3 q = vec3(c * position.x - s * position.y, s * position.x + c * position.y, position.z);
    const mat3 turn = mat3(0.00, 0.80, 0.60, -0.80, -0.36, 0.48, 0.60, -0.48, 0.64);
    // The 64^3 texture stores lattice values, so the divisor is 64 times the cell size in km.
    float weather = 0.62 * textureLod(cloudNoise, q / 48000.0 + vec3(0.17, 0.31, 0.59), 0.0).r +
        0.38 * textureLod(cloudNoise, turn * q / 16000.0 + vec3(0.63, 0.11, 0.43), 0.0).r;
    float subtropics = abs(latitude) - 0.40;
    weather += 0.035 * exp(-latitude * latitude / 0.018) -
        0.035 * exp(-subtropics * subtropics / 0.012);

    if (height >= CIRRUS_BASE)
    {
        // Stretched ice filaments occupy a separate, optically thin altitude band.
        float coverage = smoothstep(0.43, 0.67, weather);
        if (coverage <= 0.001)
            return 0.0;
        vec3 ice = turn * q;
        ice.z += height * 14.0;
        float filament = textureLod(cloudNoise, ice / vec3(25600.0, 2560.0, 1792.0), 0.0).r;
        float detail = 0.5;
        float detailWeight = 1.0 - smoothstep(3.0, 14.0, footprint);
        if (detailWeight > 0.01)
            detail = textureLod(cloudNoise, ice / vec3(6400.0, 640.0, 768.0) + vec3(0.43), 0.0).r;
        float wisps = smoothstep(0.42, 0.70, filament + 0.18 * detailWeight * (detail - 0.5));
        float layer = (height - CIRRUS_BASE) / (CLOUD_TOP - CIRRUS_BASE);
        return 0.11 * coverage * wisps * smoothstep(0.0, 0.20, layer) *
            (1.0 - smoothstep(0.65, 1.0, layer));
    }

    if (weather < 0.36)
        return 0.0;

    // A localized spiral joins the advected weather, without repeating latitude rings.
    const vec3 stormAxis = vec3(-0.6509446, -0.6509446, 0.3905667);
    vec3 unitQ = normalize(q);
    float stormRadius = length(unitQ - stormAxis) * axes.x;
    if (stormRadius < 1500.0)
    {
        float x = dot(q, vec3(0.7071068, -0.7071068, 0.0));
        float y = dot(q, vec3(0.2761724, 0.2761724, 0.9205746));
        float arm = 0.5 + 0.5 * cos(2.0 * atan(y, x + 1e-4) - stormRadius / 170.0);
        weather += 0.12 * arm * exp(-stormRadius * stormRadius / 845000.0) -
            0.15 * exp(-stormRadius * stormRadius / 6000.0);
    }

    vec3 puff = turn * (q + normalize(q) * height * 4.0);
    // Integrate unresolved noise toward its mean instead of shimmering at the globe's limb.
    float broadWeight = 1.0 - smoothstep(8.0, 35.0, footprint);
    float smallWeight = 1.0 - smoothstep(2.5, 10.0, footprint);
    float fineWeight = 1.0 - smoothstep(0.7, 3.5, footprint);
    float shape = 0.5;
    if (broadWeight > 0.01)
        shape += 0.70 * broadWeight * (textureLod(cloudNoise, puff / 2432.0, 0.0).r - 0.5);
    if (smallWeight > 0.01)
        shape += 0.30 * smallWeight * (textureLod(cloudNoise, turn * puff / 768.0 + vec3(0.37), 0.0).r - 0.5);
    float erosion = 0.5;
    if (fineWeight > 0.01)
        erosion = textureLod(cloudNoise, puff / 288.0 + vec3(0.71, 0.23, 0.49), 0.0).r;
    float body = clamp((weather - 0.515) * 3.8 + (shape - 0.5) * 1.50 -
        0.38 * fineWeight * (erosion - 0.5), 0.0, 1.0);
    float layer = (height - CLOUD_BASE) / (LOW_CLOUD_TOP - CLOUD_BASE);
    float ceiling = mix(0.55, 1.0, smoothstep(0.42, 0.70, weather));
    float profile = smoothstep(0.0, 0.12, layer) * (1.0 - smoothstep(ceiling - 0.18, ceiling, layer));
    return body * profile;
}

float cloudSunPath(vec3 position, vec3 sunDirection, vec3 axes)
{
    vec2 roots;
    if (!intersectEllipsoid(position, sunDirection, axes + vec3(CLOUD_TOP), roots))
        return 0.0;
    return clamp(roots.y, 0.0, 120.0);
}

float cloudSurfaceShadow(vec3 position, vec3 sunDirection, vec3 axes, float footprint)
{
    float end = cloudSunPath(position, sunDirection, axes);
    vec2 inner;
    float start = 0.0;
    if (intersectEllipsoid(position, sunDirection, axes + vec3(CLOUD_BASE), inner))
        start = max(inner.y, 0.0);
    float span = max(end - start, 0.0);
    if (span <= 0.0)
        return 1.0;
    // The same moving volume casts a displaced shadow along the actual solar ray.
    float column = cloudDensity(position + sunDirection * (start + 0.18 * span), axes, footprint) +
        cloudDensity(position + sunDirection * (start + 0.50 * span), axes, footprint) +
        cloudDensity(position + sunDirection * (start + 0.82 * span), axes, footprint);
    return exp(-CLOUD_EXTINCTION * column * span / 3.0);
}

vec4 integrateClouds(vec3 origin, vec3 direction, vec3 axes, vec3 sunDirection, float limit, float rayCone,
    out vec3 cloudRange)
{
    cloudRange = vec3(0.0);
    if (p[6].x < 0.5 || p[0].w < 0.5)
        return vec4(0.0, 0.0, 0.0, 1.0);
    vec2 outer, inner;
    if (!intersectEllipsoid(origin, direction, axes + vec3(CLOUD_TOP), outer))
        return vec4(0.0, 0.0, 0.0, 1.0);
    float start = max(outer.x, 0.0);
    float end = min(outer.y, limit);
    if (intersectEllipsoid(origin, direction, axes + vec3(CLOUD_BASE), inner))
    {
        if (inner.x < 0.0 && inner.y > 0.0)
            start = max(start, inner.y);
        else if (inner.x > start && inner.y > limit)
            end = min(end, inner.x);
    }
    if (end <= start)
        return vec4(0.0, 0.0, 0.0, 1.0);

    float cosine = dot(direction, sunDirection);
    const float g = 0.65;
    float phase = (1.0 - g * g) / (4.0 * PI * pow(1.0 + g * g - 2.0 * g * cosine, 1.5));
    vec3 radiance = vec3(0.0);
    float transmission = 1.0;
    float moment = 0.0;
    float cachedShadow = -1.0;
    vec3 cachedSun = vec3(0.0);
    float previous = start;
    const int CLOUD_STEPS = 16;
    float eyeHeight = max(ellipsoidHeight(origin, axes), 0.0);
    int stepCount = int(mix(16.0, 10.0, smoothstep(120.0, 1500.0, eyeHeight)) + 0.5);
    if (end - start > 180.0)
        stepCount = max(stepCount, 14); // Tangent paths retain thickness and a smooth silhouette.
    for (int i = 0; i < CLOUD_STEPS; ++i)
    {
        if (i >= stepCount)
            break;
        float fraction = float(i + 1) / float(stepCount);
        fraction = fraction * fraction * (3.0 - 2.0 * fraction);
        float next = mix(start, end, fraction);
        float distance = 0.5 * (previous + next);
        vec3 position = origin + direction * distance;
        float footprint = max(distance * rayCone, 0.02);
        float density = cloudDensity(position, axes, footprint);
        if (density > 0.001)
        {
            if ((i & 3) == 0 || cachedShadow < 0.0)
            {
                float path = cloudSunPath(position, sunDirection, axes);
                float lightFootprint = max(footprint, path * 0.025);
                float column = 0.45 * cloudDensity(position + sunDirection * (path * 0.22), axes, lightFootprint) +
                    0.55 * cloudDensity(position + sunDirection * (path * 0.70), axes, lightFootprint);
                cachedShadow = exp(-CLOUD_EXTINCTION * column * path);
                cachedSun = sunTransmittance(position, axes, sunDirection,
                    max(ellipsoidHeight(position, axes), 0.0));
            }
            float stepT = exp(-CLOUD_EXTINCTION * density * (next - previous));
            vec3 normal = normalize(position / (axes * axes));
            float day = smoothstep(-0.12, 0.15, dot(normal, sunDirection));
            vec3 ambient = mix(vec3(0.014, 0.018, 0.023), vec3(0.085, 0.105, 0.13), day);
            float edgeLight = (1.0 - cachedShadow) * cachedShadow * (1.0 - 0.5 * density);
            vec3 source = ambient + cachedSun * SOLAR_IRRADIANCE *
                ((0.14 + 0.65 * phase) * cachedShadow + 0.035 * (1.0 - cachedShadow) +
                (0.10 + phase) * edgeLight);
            float weight = transmission * (1.0 - stepT);
            radiance += weight * source;
            moment += weight * distance;
            transmission *= stepT;
            if (transmission < 0.012)
                break;
        }
        previous = next;
    }
    cloudRange = vec3(start, end, moment / max(1.0 - transmission, 1e-6));
    return vec4(radiance, transmission);
}
