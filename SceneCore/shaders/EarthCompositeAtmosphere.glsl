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

float groundDaylight(vec3 axes, vec3 sunDirection)
{
    vec3 up = normalize(p[0].xyz / (axes * axes));
    float height = max(ellipsoidHeight(p[0].xyz, axes), 0.0);
    return (1.0 - smoothstep(5.0, 20.0, height)) *
        smoothstep(0.08, 0.30, dot(up, sunDirection));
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

vec2 gfsUv(vec3 position, vec3 axes)
{
    vec3 normal = normalize(position / (axes * axes));
    float latitude = asin(clamp(normal.z, -1.0, 1.0));
    return vec2(atan(position.y, position.x) / (2.0 * PI) + 0.5 + 0.5 / 1440.0,
        ((0.5 - latitude / PI) * 720.0 + 0.5) / 721.0);
}

vec4 gfsEnvelope(vec2 forecastUv)
{
    vec4 envelope = textureLod(gfsCloudEnvelope, forecastUv, 0.0);
    // Only cloudy nodes contribute heights. Undo premultiplication after
    // geographic filtering so a clear neighbour never drags a cloud to sea level.
    envelope.rgb *= 19.125 / max(envelope.a, 0.0001);
    return envelope;
}

float gfsHeightIndex(float height)
{
    return height <= 2.0 ? height * 4.0 :
        (height <= 6.0 ? 8.0 + (height - 2.0) * 2.0 : 16.0 + (height - 6.0) / 1.5);
}

float gfsIndexHeight(float index)
{
    return index <= 8.0 ? index * 0.25 :
        (index <= 16.0 ? 2.0 + (index - 8.0) * 0.5 : 6.0 + (index - 16.0) * 1.5);
}

vec2 cloudObservation(float longitude, float latitude)
{
    vec2 weatherUv = vec2(longitude / (2.0 * PI) + 0.5,
        (PI / 3.0 - latitude) / (2.0 * PI / 3.0));
    vec4 observations = textureLod(cloudWeather, weatherUv, 0.0);
    float valid = mix(observations.g, observations.a, p[28].y);
    float observed = mix(observations.r, observations.b, p[28].y) / max(valid, 0.0001);
    float weight = valid * (1.0 - smoothstep(PI / 3.0 - 0.035, PI / 3.0, abs(latitude)));
    return vec2(observed, weight);
}

vec3 cloudColumnBounds(vec3 position, vec3 axes)
{
    if (p[28].w < 0.5)
        return vec3(CLOUD_BASE, CLOUD_TOP, 4.0);
    vec4 envelope = gfsEnvelope(gfsUv(position, axes));
    vec3 bounds = envelope.a > 0.001 ?
        vec3(max(0.0, envelope.r - 0.15), min(18.0, envelope.g + 0.15), envelope.b) : vec3(0.0);
    // A forecast can miss an entire cold deck. Retain the same independent IR
    // support in the ray bounds as in cloudDensity, including valid polar fade.
    if (p[28].x > 0.5 && envelope.a < 0.999)
    {
        vec3 normal = normalize(position / (axes * axes));
        float latitude = asin(clamp(normal.z, -1.0, 1.0));
        vec2 observation = cloudObservation(atan(position.y, position.x), latitude);
        if ((1.0 - envelope.a) * observation.y * smoothstep(0.12, 0.65, observation.x) > 0.001)
        {
            bounds.r = envelope.a > 0.001 ? min(bounds.r, 3.2) : 3.2;
            bounds.g = max(bounds.g, CLOUD_TOP);
            if (envelope.a <= 0.001) bounds.b = 5.5;
        }
    }
    return bounds;
}

vec3 cloudRayColumns(vec3 origin, vec3 direction, vec3 axes, float start, float end)
{
    vec3 bounds = cloudColumnBounds(origin + direction * (0.5 * (start + end)), axes);
    if (end - start > 16.0)
    {
        // Slanted rays can traverse several forecast nodes. Include both ends
        // before trimming the shell, rather than using only the camera's column.
        vec3 nearBounds = cloudColumnBounds(origin + direction * start, axes);
        vec3 farBounds = cloudColumnBounds(origin + direction * end, axes);
        if (nearBounds.g > nearBounds.r)
        {
            if (bounds.g <= bounds.r) bounds = nearBounds;
            bounds.r = min(bounds.r, nearBounds.r);
            bounds.g = max(bounds.g, nearBounds.g);
        }
        if (farBounds.g > farBounds.r)
        {
            if (bounds.g <= bounds.r) bounds = farBounds;
            bounds.r = min(bounds.r, farBounds.r);
            bounds.g = max(bounds.g, farBounds.g);
        }
    }
    return bounds;
}

float gfsCloudDensity(vec3 position, vec3 axes, float footprint, float height)
{
    vec3 normal = normalize(position / (axes * axes));
    float longitude = atan(position.y, position.x);
    float latitude = asin(clamp(normal.z, -1.0, 1.0));
    // GFS nodes include both poles, and longitude zero is a node rather than
    // a pixel edge. Repeat only longitude; clamp latitude at the polar centres.
    vec2 forecastUv = gfsUv(position, axes);
    vec4 cover = textureLod(gfsCloudCover, forecastUv, 0.0);
    vec4 waterWind = textureLod(gfsWaterWind, forecastUv, 0.0);
    float water = 4.0 * waterWind.r * waterWind.r; // CWAT kg/m2, inverse square-root packing.
    float middle = smoothstep(3.2, 4.5, height);
    float layerCover = height >= CIRRUS_BASE ? cover.b : mix(cover.r, cover.g, middle);
    float coverage = layerCover * mix(0.55, 1.0, cover.a);
    float observationMultiplier = 1.0;
    float satelliteSupport = 0.0;
    if (p[28].x > 0.5)
    {
        vec2 observation = cloudObservation(longitude, latitude);
        float observed = observation.x;
        float weight = observation.y;
        // IR gives geographic/cold-top evidence independently of a forecast
        // miss. Allocate that evidence to middle and high cloud, with bounded
        // support rather than painting the same observation at every height.
        float coldTop = smoothstep(0.45, 0.90, observed);
        float highLayer = p[28].w > 0.5 ? smoothstep(7.5, 10.5, height) :
            (height >= CIRRUS_BASE ? 1.0 : 0.0);
        float observedSupport = mix(middle * 0.60 * smoothstep(0.12, 0.65, observed) *
            (1.0 - 0.35 * coldTop), 0.60 * coldTop, highLayer);
        // Weak IR is not evidence against warm low cloud: keep at least 75%
        // of the model there. Cold-top layers admit stronger IR modulation.
        float modelFloor = mix(mix(0.75, 0.35, middle), 0.35, highLayer);
        observationMultiplier = mix(1.0, modelFloor + (1.25 - modelFloor) * observed, weight);
        satelliteSupport = weight * observedSupport;
        coverage *= observationMultiplier;
        coverage = 1.0 - (1.0 - clamp(coverage, 0.0, 1.0)) * (1.0 - weight * observedSupport);
    }
    coverage = clamp(coverage, 0.0, 1.0);
    if (coverage <= 0.001 && p[28].w < 0.5)
        return 0.0;

    float profile;
    if (height >= CIRRUS_BASE)
    {
        float layer = (height - CIRRUS_BASE) / (CLOUD_TOP - CIRRUS_BASE);
        profile = smoothstep(0.0, 0.20, layer) * (1.0 - smoothstep(0.65, 1.0, layer));
    }
    else
    {
        // Independent low/middle support prevents high-only forecasts from
        // producing a low deck, and vice versa. Overlap avoids an altitude seam.
        float low = smoothstep(CLOUD_BASE, 2.2, height) * (1.0 - smoothstep(3.4, 4.4, height));
        float mid = smoothstep(3.2, 4.2, height) * (1.0 - smoothstep(6.5, LOW_CLOUD_TOP, height));
        profile = mix(low, mid, middle);
    }
    if (p[28].w > 0.5)
    {
        vec4 envelope = gfsEnvelope(forecastUv);
        float modeled = textureLod(gfsCloudProfile,
            vec3(forecastUv, (gfsHeightIndex(height) + 0.5) / 25.0), 0.0).r;
        // Taper inside the actual support, including its terrain-clipped base.
        // The former binary +/-150-m gate made filtered neighbouring columns
        // acquire a visible geometric edge at a different height on every ray.
        float edgeWidth = clamp(0.15 * (envelope.g - envelope.r), 0.025, 0.15);
        modeled *= smoothstep(envelope.r, envelope.r + edgeWidth, height) *
            (1.0 - smoothstep(envelope.g - edgeWidth, envelope.g, height));
        // Absolute density already contains modeled cloud fraction and cloud
        // water/ice. Keep genuine gaps instead of applying the legacy layers.
        profile = clamp(modeled * observationMultiplier + (1.0 - envelope.a) * satelliteSupport * profile, 0.0, 1.0);
        coverage = clamp(max(cover.a, sqrt(profile)), 0.0, 1.0);
    }
    if (profile <= 0.001)
        return 0.0;
    float thickness = p[28].w > 0.5 ? 0.9 + 0.1 * sqrt(water) : 0.6 + 0.5 * sqrt(water);
    float meanDensity = p[28].w > 0.5 ? 0.50 : (height >= CIRRUS_BASE ? 0.035 : 0.12) * coverage;
    float localWeight = (1.0 - smoothstep(10.0, 100.0, max(ellipsoidHeight(p[0].xyz, axes), 0.0))) *
        (p[28].w > 0.5 ? 1.0 - smoothstep(0.15, 1.8, footprint) :
            1.0 - smoothstep(2.0, 12.0, footprint));
    float broadWeight = (1.0 - localWeight) * (1.0 - smoothstep(10.0, 35.0, footprint));
    if (localWeight <= 0.001 && broadWeight <= 0.001)
        return meanDensity * profile * thickness;

    vec2 lowWind = waterWind.gb * 255.0 - 128.0;
    vec2 wind = lowWind;
    if (height >= CIRRUS_BASE || middle > 0.001)
    {
        vec4 upperWind = textureLod(gfsUpperWind, forecastUv, 0.0);
        vec2 midWind = vec2(waterWind.a, upperWind.r) * 255.0 - 128.0;
        vec2 highWind = upperWind.gb * 255.0 - 128.0;
        wind = p[28].w > 0.5 ? mix(mix(lowWind, midWind, middle), highWind,
            smoothstep(7.5, 10.5, height)) :
            (height >= CIRRUS_BASE ? highWind : mix(lowWind, midWind, middle));
    }
    // Tangent vectors remain finite at the poles; there is no 1/cos(latitude).
    vec3 east = vec3(-sin(longitude), cos(longitude), 0.0);
    vec3 north = cross(normal, east);
    vec3 velocity = (wind.x * east + wind.y * north) * 0.001; // metres/s -> km/s.
    vec3 flow0 = COMPOSITE_NOISE_TURN * (position - velocity * p[29].x);
    vec3 flow1 = COMPOSITE_NOISE_TURN * (position - velocity * p[29].y);
    if (broadWeight > 0.001)
    {
        // A filtered, weak optical-depth modulation keeps orbital cloud sides
        // volumetric and wind-driven while the large observed footprint stays
        // Earth-fixed. Unresolved pixels converge to the analytic mean.
        vec3 vertical = vec3(0.0, 0.0, height * 32.0);
        float broad = mix(textureLod(cloudNoise, (flow0 + vertical) / 2048.0, 0.0).r,
            textureLod(cloudNoise, (flow1 + vertical) / 2048.0, 0.0).r, p[29].z);
        meanDensity *= 1.0 + 0.35 * broadWeight * (broad - 0.5);
    }
    if (localWeight <= 0.001)
        return meanDensity * profile * thickness;
    if (p[28].w > 0.5)
    {
        // A noise texel represents 750 m / 200 m, not the legacy 4-km puff.
        // Erosion removes material only from the real profile: clear gaps and
        // terrain remain clear, while cloud tops gain rounded 3-D relief.
        float ice = smoothstep(7.5, 10.5, height);
        float localDensity = 0.0;
        if (ice < 0.999)
        {
            float puff = mix(textureLod(cloudNoise, flow0 / 48.0 + vec3(0.19, 0.53, 0.31), 0.0).r,
                textureLod(cloudNoise, flow1 / 48.0 + vec3(0.19, 0.53, 0.31), 0.0).r, p[29].z);
            float edge = mix(textureLod(cloudNoise, COMPOSITE_NOISE_TURN * flow0 / 12.8 + vec3(0.63, 0.21, 0.47), 0.0).r,
                textureLod(cloudNoise, COMPOSITE_NOISE_TURN * flow1 / 12.8 + vec3(0.63, 0.21, 0.47), 0.0).r, p[29].z);
            float shape = 0.70 * puff + 0.30 * edge;
            float erosion = mix(0.035, 0.30, 1.0 - smoothstep(0.25, 0.75, shape));
            float eroded = max(profile - erosion, 0.0) / (1.0 - erosion);
            // Erode resolved dense edges, retaining optically weak decks rather
            // than imposing an absolute minimum condensate for local visibility.
            float thinFloor = 0.60 * profile * (1.0 - smoothstep(0.02, 0.18, profile));
            localDensity = 0.80 * max(eroded, thinFloor);
        }
        if (ice > 0.001)
        {
            vec3 scale = vec3(1280.0, 128.0, 96.0);
            float filament = mix(textureLod(cloudNoise, flow0 / scale, 0.0).r,
                textureLod(cloudNoise, flow1 / scale, 0.0).r, p[29].z);
            float erosion = mix(0.025, 0.18, 1.0 - smoothstep(0.25, 0.75, filament));
            float thinFloor = 0.80 * profile * (1.0 - smoothstep(0.02, 0.18, profile));
            float iceDensity = 0.65 * max(max(profile - erosion, 0.0) / (1.0 - erosion), thinFloor);
            localDensity = mix(localDensity, iceDensity, ice);
        }
        return mix(meanDensity * profile, localDensity, localWeight) * thickness;
    }
    // The zero-weight phase can reset without a visible discontinuity. Two
    // bounded phases avoid accumulated shear under spatially varying winds.
    float detail;
    if (height >= CIRRUS_BASE)
    {
        vec3 scale = vec3(25600.0, 2560.0, 1792.0);
        detail = mix(textureLod(cloudNoise, flow0 / scale, 0.0).r,
            textureLod(cloudNoise, flow1 / scale, 0.0).r, p[29].z);
        detail = 0.07 * coverage * smoothstep(0.35, 0.70, detail);
    }
    else
    {
        float puff = mix(textureLod(cloudNoise, flow0 / 256.0 + vec3(0.19, 0.53, 0.31), 0.0).r,
            textureLod(cloudNoise, flow1 / 256.0 + vec3(0.19, 0.53, 0.31), 0.0).r, p[29].z);
        float edge = mix(textureLod(cloudNoise, COMPOSITE_NOISE_TURN * flow0 / 96.0 + vec3(0.63, 0.21, 0.47), 0.0).r,
            textureLod(cloudNoise, COMPOSITE_NOISE_TURN * flow1 / 96.0 + vec3(0.63, 0.21, 0.47), 0.0).r, p[29].z);
        detail = coverage * mix(0.012, 0.26,
            smoothstep(0.47, 0.80, 0.72 * puff + 0.28 * edge + 0.45 * (coverage - 0.5)));
    }
    return mix(meanDensity, detail, localWeight) * profile * thickness;
}

float cloudDensity(vec3 position, vec3 axes, float footprint)
{
    float height = ellipsoidHeight(position, axes);
    if (p[28].w > 0.5)
    {
        if (height <= 0.0 || height >= 18.0)
            return 0.0;
    }
    else if (height <= CLOUD_BASE || height >= CLOUD_TOP || (height > LOW_CLOUD_TOP && height < CIRRUS_BASE))
        return 0.0;
    if (p[28].z > 0.5)
        return gfsCloudDensity(position, axes, footprint, height);
    vec3 normal = normalize(position / (axes * axes));
    float latitude = normal.z;
    float wind = p[6].y + 0.12 * (1.0 - latitude * latitude) * sin(2.0 * p[6].y + 6.0 * latitude) +
        0.10 * sin(9.0 * latitude + p[6].y);
    float c = cos(wind), s = sin(wind);
    vec3 q = vec3(c * position.x - s * position.y, s * position.x + c * position.y, position.z);
    // Observations remain Earth-fixed; only the local volumetric detail advects.
    float observedWeight = 0.0;
    float observedCloud = 0.0;
    float broadObservation = 0.0;
    if (p[28].x > 0.5)
    {
        float lat = asin(clamp(normal.z, -1.0, 1.0));
        vec2 weatherUv = vec2(atan(position.y, position.x) / (2.0 * PI) + 0.5,
            (PI / 3.0 - lat) / (2.0 * PI / 3.0));
        vec4 observations = textureLod(cloudWeather, weatherUv, 0.0);
        // Blend premultiplied valid samples so missing cells never become clear sky.
        float valid = mix(observations.g, observations.a, p[28].y);
        observedCloud = mix(observations.r, observations.b, p[28].y) / max(valid, 0.0001);
        float polarFade = 1.0 - smoothstep(PI / 3.0 - 0.035, PI / 3.0, abs(lat));
        float viewHeight = max(ellipsoidHeight(p[0].xyz, axes), 0.0);
        observedWeight = valid * polarFade;
        broadObservation = observedWeight * smoothstep(10.0, 100.0, viewHeight);
    }
    float weather = mix(0.34, 0.80, observedCloud);
    if (observedWeight < 0.999)
    {
        // The 64^3 texture stores lattice values; fully observed cells need no synthetic weather.
        float procedural = 0.62 * textureLod(cloudNoise, q / 48000.0 + vec3(0.17, 0.31, 0.59), 0.0).r +
            0.38 * textureLod(cloudNoise, COMPOSITE_NOISE_TURN * q / 16000.0 + vec3(0.63, 0.11, 0.43), 0.0).r;
        float subtropics = abs(latitude) - 0.40;
        procedural += 0.035 * exp(-latitude * latitude / 0.018) -
            0.035 * exp(-subtropics * subtropics / 0.012);
        weather = mix(procedural, weather, observedWeight);
    }
    float observedDetail = 1.0;
    if (broadObservation > 0.001)
    {
        // One slowly varying, height-resolved field adds optical depth variation
        // inside the observed system without moving its geographic boundary.
        vec3 detailPosition = COMPOSITE_NOISE_TURN * position;
        detailPosition.z += height * 80.0;
        float detail = textureLod(cloudNoise, detailPosition / 6400.0 + vec3(0.29), 0.0).r;
        observedDetail = mix(0.55, 1.15, detail);
    }

    if (height >= CIRRUS_BASE)
    {
        // Stretched ice filaments occupy a separate, optically thin altitude band.
        float coverage = mix(smoothstep(0.43, 0.67, weather),
            0.32 * observedCloud * observedDetail, broadObservation);
        if (coverage <= 0.001)
            return 0.0;
        vec3 ice = COMPOSITE_NOISE_TURN * q;
        ice.z += height * 14.0;
        float wisps = 1.0;
        if (broadObservation < 0.999)
        {
            float filament = textureLod(cloudNoise, ice / vec3(25600.0, 2560.0, 1792.0), 0.0).r;
            float detail = 0.5;
            float detailWeight = 1.0 - smoothstep(3.0, 14.0, footprint);
            if (detailWeight > 0.01)
                detail = textureLod(cloudNoise, ice / vec3(6400.0, 640.0, 768.0) + vec3(0.43), 0.0).r;
            wisps = smoothstep(0.42, 0.70, filament + 0.18 * detailWeight * (detail - 0.5));
            wisps = mix(wisps, 1.0, broadObservation);
        }
        float layer = (height - CIRRUS_BASE) / (CLOUD_TOP - CIRRUS_BASE);
        return 0.11 * coverage * wisps * smoothstep(0.0, 0.20, layer) *
            (1.0 - smoothstep(0.65, 1.0, layer));
    }

    if (weather < 0.36 && broadObservation < 0.001)
        return 0.0;

    // A localized spiral joins the advected weather, without repeating latitude rings.
    const vec3 stormAxis = vec3(-0.6509446, -0.6509446, 0.3905667);
    vec3 unitQ = normalize(q);
    float stormRadius = length(unitQ - stormAxis) * axes.x;
    if (stormRadius < 1500.0 && observedWeight < 0.999)
    {
        float x = dot(q, vec3(0.7071068, -0.7071068, 0.0));
        float y = dot(q, vec3(0.2761724, 0.2761724, 0.9205746));
        float arm = 0.5 + 0.5 * cos(2.0 * atan(y, x + 1e-4) - stormRadius / 170.0);
        weather += (1.0 - observedWeight) * (0.12 * arm * exp(-stormRadius * stormRadius / 845000.0) -
            0.15 * exp(-stormRadius * stormRadius / 6000.0));
    }

    float lowDay = groundDaylight(axes, normalize(p[4].xyz));
    float body = 0.0;
    if (lowDay < 0.999 && broadObservation < 0.999)
    {
        vec3 puff = COMPOSITE_NOISE_TURN * (q + normalize(q) * height * 4.0);
        // Integrate unresolved noise toward its mean instead of shimmering at the globe's limb.
        float broadWeight = 1.0 - smoothstep(8.0, 35.0, footprint);
        float smallWeight = 1.0 - smoothstep(2.5, 10.0, footprint);
        float fineWeight = 1.0 - smoothstep(0.7, 3.5, footprint);
        float shape = 0.5;
        if (broadWeight > 0.01)
            shape += 0.70 * broadWeight * (textureLod(cloudNoise, puff / 2432.0, 0.0).r - 0.5);
        if (smallWeight > 0.01)
            shape += 0.30 * smallWeight * (textureLod(cloudNoise, COMPOSITE_NOISE_TURN * puff / 768.0 + vec3(0.37), 0.0).r - 0.5);
        float erosion = 0.5;
        if (fineWeight > 0.01)
            erosion = textureLod(cloudNoise, puff / 288.0 + vec3(0.71, 0.23, 0.49), 0.0).r;
        body = clamp((weather - 0.515) * 3.8 + (shape - 0.5) * 1.50 -
            0.38 * fineWeight * (erosion - 0.5), 0.0, 1.0);
    }
    if (lowDay > 0.001 && broadObservation < 0.999)
    {
        // Local cumulus uses an independent, unsheared three-dimensional field.
        // The original height-amplified puff is suitable for orbital filtering,
        // but turns ground-level cloud sides into horizontally stretched sheets.
        vec3 localPosition = COMPOSITE_NOISE_TURN * q;
        float resolved = 1.0 - smoothstep(0.7, 4.0, footprint);
        // A distant pixel integrates the density distribution instead of
        // repeatedly crossing unresolved tiny cells and creating horizon bands.
        float average = 0.035 * smoothstep(0.40, 0.70, weather);
        float localBody = average;
        if (resolved > 0.001)
        {
            float cumulus = textureLod(cloudNoise, localPosition / 256.0 + vec3(0.19, 0.53, 0.31), 0.0).r;
            float edge = textureLod(cloudNoise, COMPOSITE_NOISE_TURN * localPosition / 96.0 + vec3(0.63, 0.21, 0.47), 0.0).r;
            localBody = clamp((weather - 0.57) * 1.0 + (cumulus - 0.60) * 3.0 +
                (edge - 0.5) * 0.45, 0.0, 1.0);
        }
        body = mix(body, mix(average, localBody, resolved), lowDay);
    }
    // At ground level keep the filtered 3-D field, with observation-driven coverage.
    // Only orbital views converge to a broad, unsheared observed density.
    // Continuous optical depth retains warm/thin-cloud transparency instead of
    // thresholding the already decoded observation a second time.
    float observedBody = 0.10 * observedCloud * mix(0.45, 1.0, observedCloud) * observedDetail;
    body = mix(body, observedBody, broadObservation);
    float layer = (height - CLOUD_BASE) / (LOW_CLOUD_TOP - CLOUD_BASE);
    float ceiling = mix(0.55, 1.0, smoothstep(0.42, 0.70, weather));
    float profile = smoothstep(0.0, 0.12, layer) * (1.0 - smoothstep(ceiling - 0.18, ceiling, layer));
    return body * profile;
}

float cloudSunPath(vec3 position, vec3 sunDirection, vec3 axes)
{
    vec2 roots;
    float top = CLOUD_TOP;
    if (p[28].w > 0.5)
    {
        // Density, view rays, surface shadows and reflection all use this same
        // column envelope. A legacy 12.5-km ceiling would cut high modeled ice.
        vec3 bounds = cloudColumnBounds(position, axes);
        top = max(bounds.g, max(ellipsoidHeight(position, axes), 0.0) + 0.075);
    }
    if (!intersectEllipsoid(position, sunDirection, axes + vec3(top), roots))
        return 0.0;
    return clamp(roots.y, 0.0, 120.0);
}

float cloudSurfaceShadow(vec3 position, vec3 sunDirection, vec3 axes, float footprint)
{
    float end = cloudSunPath(position, sunDirection, axes);
    vec3 bounds = vec3(CLOUD_BASE, CLOUD_TOP, 4.0);
    if (p[28].w > 0.5)
    {
        vec2 outer;
        if (!intersectEllipsoid(position, sunDirection, axes + vec3(18.0), outer)) return 1.0;
        bounds = cloudRayColumns(position, sunDirection, axes, 0.0, clamp(outer.y, 0.0, 120.0));
        if (bounds.g <= bounds.r) return 1.0;
        if (intersectEllipsoid(position, sunDirection, axes + vec3(bounds.g), outer))
            end = clamp(outer.y, 0.0, 120.0);
    }
    vec2 inner;
    float start = 0.0;
    if (intersectEllipsoid(position, sunDirection, axes + vec3(bounds.r), inner))
        start = max(inner.y, 0.0);
    float span = max(end - start, 0.0);
    if (span <= 0.0)
        return 1.0;
    // The same moving volume casts a displaced shadow along the actual solar ray.
    float middleDistance = start + 0.50 * span;
    if (p[28].w > 0.5 && intersectEllipsoid(position, sunDirection, axes + vec3(bounds.b), inner))
        middleDistance = clamp(inner.y, start, end);
    float column = cloudDensity(position + sunDirection * (start + 0.18 * span), axes, footprint) +
        cloudDensity(position + sunDirection * middleDistance, axes, footprint) +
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
    float lowDay = groundDaylight(axes, sunDirection);
    float eyeHeight = max(ellipsoidHeight(origin, axes), 0.0);
    vec3 bounds = vec3(CLOUD_BASE, CLOUD_TOP, 4.0);
    if (!intersectEllipsoid(origin, direction, axes + vec3(p[28].w > 0.5 ? 18.0 : CLOUD_TOP), outer))
        return vec4(0.0, 0.0, 0.0, 1.0);
    float start = max(outer.x, 0.0);
    float end = min(outer.y, limit);
    if (end <= start)
        return vec4(0.0, 0.0, 0.0, 1.0);
    if (p[28].w > 0.5)
    {
        bounds = cloudRayColumns(origin, direction, axes, start, end);
        // Nearby and grazing rays can cross cloudy nodes missed by a few
        // metadata probes. Let the actual 3-D density define their boundary;
        // keep the tight envelope for resolved orbital columns.
        float openShell = max(1.0 - smoothstep(20.0, 100.0, eyeHeight),
            smoothstep(40.0, 140.0, end - start));
        bounds.r = mix(bounds.r, 0.0, openShell);
        bounds.g = mix(bounds.g, 18.0, openShell);
        if (bounds.g <= bounds.r)
            return vec4(0.0, 0.0, 0.0, 1.0);
        if (intersectEllipsoid(origin, direction, axes + vec3(bounds.g), outer))
        {
            start = max(start, outer.x);
            end = min(end, outer.y);
        }
    }
    if (intersectEllipsoid(origin, direction, axes + vec3(bounds.r), inner))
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
    const int CLOUD_STEPS = 24;
    int stepCount = int(mix(16.0, 10.0, smoothstep(120.0, 1500.0, eyeHeight)) + 0.5);
    if (end - start > 180.0)
        stepCount = max(stepCount, 14); // Tangent paths retain thickness and a smooth silhouette.
    stepCount = int(mix(float(stepCount), 24.0, lowDay) + 0.5);
    float belowCloud = 1.0 - smoothstep(bounds.r - 0.1, bounds.r + 0.1, eyeHeight);
    // Keep the same nearby sample pattern below, within and above the cloud.
    // Disabling it at the cloud base made silhouettes jump as the eye rose.
    float fixedSteps = p[28].w > 0.5 ? 1.0 - smoothstep(10.0, 60.0, eyeHeight) : lowDay * belowCloud;
    float startHeight = 0.0;
    float endHeight = 0.0;
    if (p[28].w > 0.5)
    {
        startHeight = ellipsoidHeight(origin + direction * start, axes);
        endHeight = ellipsoidHeight(origin + direction * end, axes);
    }
    bool heightSteps = p[28].w > 0.5 && abs(endHeight - startHeight) > 0.25 &&
        dot(origin + direction * start, direction) * dot(origin + direction * end, direction) > 0.0;
    for (int i = 0; i < CLOUD_STEPS; ++i)
    {
        if (i >= stepCount)
            break;
        float fraction = float(i + 1) / float(stepCount);
        fraction = fraction * fraction * (3.0 - 2.0 * fraction);
        float next = mix(start, end, fraction);
        if (heightSteps)
        {
            // Match the nonuniform profile grid: low cloud retains its 250-m
            // detail instead of sharing uniform steps with the 18-km ice column.
            float targetHeight = gfsIndexHeight(mix(gfsHeightIndex(startHeight),
                gfsHeightIndex(endHeight), fraction));
            vec2 layerHit;
            if (intersectEllipsoid(origin, direction, axes + vec3(targetHeight), layerHit))
                next = clamp(endHeight > startHeight ? layerHit.y : layerHit.x, start, end);
        }
        if (fixedSteps > 0.001)
        {
            // Fixed camera distances keep adjacent rays in the same cloud
            // cells. Proportional shell distances sweep across small cells as
            // elevation changes and form horizontal teeth on the silhouettes.
            float sampleFraction = float(i + 1) / float(stepCount);
            float localFraction = clamp((1.2 * sampleFraction - 0.05) / 0.95, 0.0, 1.0);
            float localNext = sampleFraction <= 5.0 / 6.0 ?
                (p[28].w > 0.5 ? 0.125 * pow(55.0 / 0.125, localFraction) :
                    3.0 * pow(55.0 / 3.0, localFraction)) :
                55.0 * exp2(18.0 * (sampleFraction - 5.0 / 6.0));
            if (i + 1 == stepCount) localNext = end;
            next = mix(next, clamp(localNext, start, end), fixedSteps);
        }
        if (next <= previous) continue;
        float distance = 0.5 * (previous + next);
        vec3 position = origin + direction * distance;
        float footprint = max(distance * rayCone, 0.02);
        footprint = max(footprint, lowDay * 0.22 * (next - previous));
        float distanceWeight = p[28].w > 0.5 ? 1.0 :
            1.0 - fixedSteps * smoothstep(45.0, 90.0, distance);
        if (distanceWeight <= 0.001)
        {
            previous = next;
            continue;
        }
        float density = cloudDensity(position, axes, footprint);
        density *= distanceWeight;
        if (density > 0.001)
        {
            if ((i & 3) == 0 || cachedShadow < 0.0)
            {
                cachedShadow = 1.0;
                if (lowDay < 0.999)
                {
                    float path = cloudSunPath(position, sunDirection, axes);
                    float lightFootprint = max(footprint, path * 0.025);
                    float column = 0.45 * cloudDensity(position + sunDirection * (path * 0.22), axes, lightFootprint) +
                        0.55 * cloudDensity(position + sunDirection * (path * 0.70), axes, lightFootprint);
                    cachedShadow = exp(-CLOUD_EXTINCTION * column * path);
                }
                cachedSun = sunTransmittance(position, axes, sunDirection,
                    max(ellipsoidHeight(position, axes), 0.0));
            }
            float visibility = cachedShadow;
            if (lowDay > 0.001)
            {
                // The near field cannot reuse a four-step shadow across a cloud
                // edge. One local optical-depth sample keeps the edge continuous.
                float path = cloudSunPath(position, sunDirection, axes);
                float column = cloudDensity(position + sunDirection * (path * 0.38), axes,
                    max(footprint, path * 0.018));
                float localShadow = exp(-CLOUD_EXTINCTION * column * path);
                visibility = mix(cachedShadow, localShadow, lowDay);
            }
            float stepT = exp(-CLOUD_EXTINCTION * density * (next - previous));
            vec3 normal = normalize(position / (axes * axes));
            float day = smoothstep(-0.12, 0.15, dot(normal, sunDirection));
            vec3 ambient = mix(vec3(0.014, 0.018, 0.023), vec3(0.085, 0.105, 0.13), day);
            float edgeLight = (1.0 - visibility) * visibility * (1.0 - 0.5 * density);
            float sunEnergy = rec709Luminance(cachedSun);
            // High-sun cloud interiors receive spectrally broader, multiply
            // scattered light. Low-sun colour continues to use the solar column.
            vec3 cloudSun = mix(cachedSun, vec3(sunEnergy), 0.65 * lowDay);
            vec3 source = ambient + cloudSun * SOLAR_IRRADIANCE *
                ((0.14 + 0.65 * phase) * visibility + 0.035 * (1.0 - visibility) +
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
