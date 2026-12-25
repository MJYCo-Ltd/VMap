vec3 probeDirection(int face, vec2 st)
{
    if (face == 0) return normalize(vec3(1.0, -st.y, -st.x));
    if (face == 1) return normalize(vec3(-1.0, -st.y, st.x));
    if (face == 2) return normalize(vec3(st.x, 1.0, st.y));
    if (face == 3) return normalize(vec3(st.x, -1.0, -st.y));
    if (face == 4) return normalize(vec3(st.x, -st.y, 1.0));
    return normalize(vec3(-st.x, -st.y, -1.0));
}

vec3 probeAddress(vec3 direction)
{
    vec3 a = abs(direction);
    int face;
    vec2 st;
    if (a.x >= a.y && a.x >= a.z)
    {
        face = direction.x >= 0.0 ? 0 : 1;
        st = vec2(direction.x >= 0.0 ? -direction.z : direction.z, -direction.y) / max(a.x, 1e-8);
    }
    else if (a.y >= a.z)
    {
        face = direction.y >= 0.0 ? 2 : 3;
        st = vec2(direction.x, direction.y >= 0.0 ? direction.z : -direction.z) / max(a.y, 1e-8);
    }
    else
    {
        face = direction.z >= 0.0 ? 4 : 5;
        st = vec2(direction.z >= 0.0 ? direction.x : -direction.x, -direction.y) / max(a.z, 1e-8);
    }
    return vec3(st * 0.5 + 0.5, float(face));
}

vec3 probeCenter(int probe)
{
    return probe == 0 ? p[9].xyz : (probe == 1 ? p[26].xyz : p[27].xyz);
}

vec4 probeSurface(int probe, vec3 lookup, out vec3 surface, out ivec3 location)
{
    ivec2 size = textureSize(reflectionProbe, 0);
    int side = max(size.x / 3, 1);
    vec3 address = probeAddress(lookup);
    int face = int(address.z);
    ivec2 pixel = clamp(ivec2(address.xy * float(side)), ivec2(0), ivec2(side - 1));
    ivec2 atlas = ivec2(face % 3, face / 3 + 2 * probe) * side + pixel;
    vec4 data = texelFetch(reflectionProbe, clamp(atlas, ivec2(0), size - 1), 0);
    location = ivec3(pixel, face);
    surface = probeCenter(probe) + probeDirection(face, (vec2(pixel) + 0.5) * (2.0 / float(side)) - 1.0) * data.a;
    return data;
}

vec4 probeTexel(int probe, int face, vec2 pixel, out vec3 surface)
{
    float side = float(max(textureSize(reflectionProbe, 0).x / 3, 1));
    ivec3 location;
    return probeSurface(probe, probeDirection(face, (pixel + 0.5) * (2.0 / side) - 1.0), surface, location);
}

float probePlane(int probe, vec3 surface, ivec3 location, vec3 lower, vec3 upper, float padding,
    out vec3 normal, out float curvature)
{
    vec3 rightPoint, leftPoint, downPoint, upPoint;
    vec4 right = probeTexel(probe, location.z, vec2(location.xy) + vec2(1.0, 0.0), rightPoint);
    vec4 left = probeTexel(probe, location.z, vec2(location.xy) - vec2(1.0, 0.0), leftPoint);
    vec4 down = probeTexel(probe, location.z, vec2(location.xy) + vec2(0.0, 1.0), downPoint);
    vec4 up = probeTexel(probe, location.z, vec2(location.xy) - vec2(0.0, 1.0), upPoint);
    bool vr = right.a > 0.0 && all(greaterThanEqual(rightPoint, lower - vec3(padding))) && all(lessThanEqual(rightPoint, upper + vec3(padding)));
    bool vl = left.a > 0.0 && all(greaterThanEqual(leftPoint, lower - vec3(padding))) && all(lessThanEqual(leftPoint, upper + vec3(padding)));
    bool vd = down.a > 0.0 && all(greaterThanEqual(downPoint, lower - vec3(padding))) && all(lessThanEqual(downPoint, upper + vec3(padding)));
    bool vu = up.a > 0.0 && all(greaterThanEqual(upPoint, lower - vec3(padding))) && all(lessThanEqual(upPoint, upper + vec3(padding)));
    normal = vec3(0.0);
    curvature = 0.0;
    if ((!vr && !vl) || (!vd && !vu)) return 0.0;
    vec3 dx = !vr || (vl && length(surface - leftPoint) < length(rightPoint - surface)) ? surface - leftPoint : rightPoint - surface;
    vec3 dy = !vd || (vu && length(surface - upPoint) < length(downPoint - surface)) ? surface - upPoint : downPoint - surface;
    normal = cross(dx, dy);
    float magnitude = length(normal);
    float area = magnitude / max(length(dx) * length(dy), 1e-12);
    normal /= max(magnitude, 1e-10);
    if (dot(normal, surface - probeCenter(probe)) > 0.0) normal = -normal;
    if (vr && vl && vd && vu)
    {
        vec3 oppositeA = cross(rightPoint - surface, downPoint - surface);
        vec3 oppositeB = cross(surface - leftPoint, surface - upPoint);
        float agreement = dot(oppositeA, oppositeB) / max(length(oppositeA) * length(oppositeB), 1e-12);
        float bend = max(max(abs(dot(normal, rightPoint - surface)), abs(dot(normal, leftPoint - surface))),
            max(abs(dot(normal, downPoint - surface)), abs(dot(normal, upPoint - surface))));
        // Only coherent curvature receives a sub-texel allowance; a corner or depth jump does not.
        curvature = min(0.20 * padding, 0.65 * bend) * smoothstep(0.94, 0.995, agreement);
    }
    // Slanted planar faces have highly anisotropic texel footprints, not unreliable normals.
    return smoothstep(0.0002, 0.002, area);
}

vec4 filteredProbe(int probe, vec3 point, float radialDepth, float tolerance, vec3 planeNormal, float planeTolerance)
{
    float side = float(max(textureSize(reflectionProbe, 0).x / 3, 1));
    vec3 address = probeAddress(point - probeCenter(probe));
    vec2 coordinate = address.xy * side - 0.5;
    vec2 base = floor(coordinate), f = fract(coordinate);
    vec3 color = vec3(0.0);
    float coverage = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        vec2 offset = vec2(float(i & 1), float(i >> 1));
        vec3 surface;
        vec4 data = probeTexel(probe, int(address.z), base + offset, surface);
        if (data.a <= 0.0) continue;
        float weight = (offset.x > 0.5 ? f.x : 1.0 - f.x) * (offset.y > 0.5 ? f.y : 1.0 - f.y);
        float error = dot(planeNormal, planeNormal) > 0.5 ?
            abs(dot(planeNormal, surface - point)) / planeTolerance : abs(data.a - radialDepth) / tolerance;
        weight *= 1.0 - smoothstep(1.0, 3.0, error);
        color += max(data.rgb, vec3(0.0)) * weight;
        coverage += weight;
    }
    return vec4(color / max(coverage, 1e-5), coverage);
}

vec4 screenReflectionTrace(vec3 point, vec3 normal, float footprint, float roughness, vec2 bounds, out float nearestTravel)
{
    nearestTravel = 1e20;
    float distance = length(point);
    float materialFade = 1.0 - smoothstep(0.22, 0.58, roughness);
    if (p[8].x <= 0.001 || p[6].w < 0.5 || materialFade <= 0.001 || distance > 18.0 || footprint > 0.025)
        return vec4(0.0);

    vec3 incoming = point / max(distance, 1e-5);
    vec3 direction = reflect(incoming, normal);
    float bias = max(0.00015, footprint * 0.65);
    vec3 start = point + normal * bias + direction * max(bias, footprint * 1.25);
    float range = clamp(distance * 1.2, 0.12, 2.5);
    float z0 = dot(start, p[3].xyz);
    float dz = dot(direction, p[3].xyz);
    float nearPlane = max(p[5].w * 1.05, 0.00001);
    if (z0 <= nearPlane)
        return vec4(0.0);
    if (dz < 0.0)
        range = min(range, 0.95 * (nearPlane - z0) / dz);
    if (range <= bias * 4.0)
        return vec4(0.0);
    float firstDistance = max(bounds.x, 0.0);
    float lastDistance = min(bounds.y, range);
    if (lastDistance <= firstDistance)
        return vec4(0.0);
    vec3 clippedStart = start + direction * firstDistance;
    vec3 end = start + direction * lastDistance;
    z0 = dot(clippedStart, p[3].xyz);
    float z1 = dot(end, p[3].xyz);
    vec2 firstUv = reflectionUv(clippedStart), lastUv = reflectionUv(end);
    vec2 delta = lastUv - firstUv;
    float pixelLength = max(abs(delta.x / p[7].z), abs(delta.y / p[7].w));
    if (pixelLength < 2.0)
        return vec4(0.0);

    // Empty prefixes and suffixes were removed with the instance boxes before any scene-depth read.
    float screenLimit = min(1.0, (0.90 / p[7].w) / pixelLength);
    int steps = clamp(int(ceil(pixelLength * screenLimit / 6.0)), 1, 48);
    float inverseZ0 = 1.0 / z0, inverseZ1 = 1.0 / z1;
    float previous = 0.0;
    float previousGap = -1e10;
    float thickness = max(0.0008, footprint * 2.5);
    for (int i = 0; i < 48; ++i)
    {
        if (i >= steps) break;
        float fraction = screenLimit * float(i + 1) / float(steps);
        vec2 sampleUv = firstUv + delta * fraction;
        if (any(lessThan(sampleUv, 2.0 * p[7].zw)) || any(greaterThan(sampleUv, vec2(1.0) - 2.0 * p[7].zw)))
            return vec4(0.0);
        float depth = textureLod(sceneDepth, sampleUv, 0.0).r;
        float probeZ = 1.0 / mix(inverseZ0, inverseZ1, fraction);
        float sampleZ = depth > 0.0 ? p[5].w / max(depth + p[5].z, 1e-10) : 1e20;
        float gap = probeZ - sampleZ;
        if (depth > 0.0 && gap >= 0.0 && previousGap <= 0.0)
        {
            float low = previous, high = fraction;
            for (int refine = 0; refine < 6; ++refine)
            {
                float middle = 0.5 * (low + high);
                vec2 middleUv = firstUv + delta * middle;
                float middleDepth = textureLod(sceneDepth, middleUv, 0.0).r;
                float middleZ = 1.0 / mix(inverseZ0, inverseZ1, middle);
                float surfaceZ = middleDepth > 0.0 ? p[5].w / max(middleDepth + p[5].z, 1e-10) : 1e20;
                if (middleZ >= surfaceZ) high = middle; else low = middle;
            }
            // D32 is nearest sampled. Unproject its actual texel center, not an unrelated subpixel ray.
            vec2 hitUv = (floor((firstUv + delta * high) / p[7].zw) + 0.5) * p[7].zw;
            float hitDepth = textureLod(sceneDepth, hitUv, 0.0).r;
            vec3 hit = relativeDepthPoint(hitUv, hitDepth);
            vec2 rayPixels = delta / p[7].zw;
            float hitFraction = clamp(dot((hitUv - firstUv) / p[7].zw, rayPixels) /
                dot(rayPixels, rayPixels), previous, fraction);
            float hitZ = 1.0 / mix(inverseZ0, inverseZ1, hitFraction);
            float difference = hitZ - dot(hit, p[3].xyz);
            float travel = dot(hit - start, direction);
            float slab = thickness + max(travel, 0.0) * 0.012;
            float separation = dot(normal, hit - point);
            float transverse = length(hit - start - direction * travel);
            // The first crossed surface must itself be a model; never tunnel through ground or silhouettes.
            vec4 target = nearestScene(hitUv);
            if (modelMaterial(target.a).z < 0.5 || travel <= bias * 4.0 || travel >= range ||
                separation <= bias || abs(difference) > slab || transverse > slab * 2.0)
                return vec4(0.0);

            float facing = 0.0;
            float rightDepth = textureLod(sceneDepth, hitUv + vec2(p[7].z, 0.0), 0.0).r;
            float downDepth = textureLod(sceneDepth, hitUv + vec2(0.0, p[7].w), 0.0).r;
            if (rightDepth > 0.0 && downDepth > 0.0)
            {
                vec3 dx = relativeDepthPoint(hitUv + vec2(p[7].z, 0.0), rightDepth) - hit;
                vec3 dy = relativeDepthPoint(hitUv + vec2(0.0, p[7].w), downDepth) - hit;
                float dxLength = length(dx), dyLength = length(dy);
                float continuity = 1.0 - smoothstep(1.5, 4.0, max(dxLength, dyLength) / max(slab, 1e-5));
                vec3 n = cross(dx, dy);
                float magnitude = length(n);
                float area = magnitude / max(dxLength * dyLength, 1e-12);
                n /= max(magnitude, 1e-10);
                if (dot(n, hit) > 0.0) n = -n;
                facing = continuity * smoothstep(0.02, 0.15, area) * smoothstep(0.01, 0.18, dot(n, -direction));
            }
            float hitEdge = min(min(hitUv.x / p[7].z, hitUv.y / p[7].w),
                min((1.0 - hitUv.x) / p[7].z, (1.0 - hitUv.y) / p[7].w));
            float receiverEdge = min(min(uv.x / p[7].z, uv.y / p[7].w),
                min((1.0 - uv.x) / p[7].z, (1.0 - uv.y) / p[7].w));
            float budgetFade = screenLimit < 0.999 ?
                1.0 - smoothstep(screenLimit * 0.85, screenLimit, hitFraction) : 1.0;
            float confidence = materialFade * facing * budgetFade *
                smoothstep(2.0, 20.0, min(hitEdge, receiverEdge)) *
                smoothstep(bias, bias * 3.0 + footprint, separation) *
                (1.0 - smoothstep(range * 0.65, range, travel)) *
                (1.0 - smoothstep(slab * 0.50, slab, abs(difference))) *
                (1.0 - smoothstep(8.0, 18.0, distance));
            vec3 color = max(target.rgb, vec3(0.0));
            color *= 8.0 / max(8.0, max(color.r, max(color.g, color.b)));
            nearestTravel = travel;
            return vec4(color, confidence);
        }
        previous = fraction;
        previousGap = gap;
    }
    return vec4(0.0);
}

float probeRating(int probe, vec3 center, vec3 size, vec3 receiver)
{
    if ((probe == 1 && p[26].w < 0.5) || (probe == 2 && p[27].w < 0.5)) return -1.0;
    vec3 offset = center - probeCenter(probe);
    float distance = max(length(offset), 0.001);
    vec3 view = offset / distance;
    vec3 projected = size * sqrt(max(vec3(0.0), vec3(1.0) - view * view));
    float major = max(projected.x, max(projected.y, projected.z));
    float area = dot(abs(view), vec3(size.y * size.z, size.x * size.z, size.x * size.y));
    float minor = area / max(major, 0.0001);
    float side = float(max(textureSize(reflectionProbe, 0).x / 3, 1));
    float pixels = 0.5 * side * max(minor, 0.0001) / distance;
    float parallax = length(probeCenter(probe) - receiver) / distance;
    return min(pixels, 32.0) / (1.0 + 0.20 * parallax);
}

vec4 probeReflection(vec3 point, vec3 normal, vec3 start, vec3 direction,
    float bias, float footprint, float range, out float nearestTravel)
{
    nearestTravel = 1e20;
    vec2 intervals[8];
    int instances[8];
    int count = 0;
    int boxes = clamp(int(p[9].w + 0.5), 0, 8);
    float padding = max(0.0005, footprint * 1.75);
    float minimum = max(bias * 4.0, footprint * 2.5);
    for (int i = 0; i < 8; ++i)
    {
        if (i >= boxes) break;
        if (p[10 + 2 * i].w < 0.5 || p[11 + 2 * i].w < 0.5) continue;
        vec2 interval;
        if (!reflectionBox(start, direction, p[10 + 2 * i].xyz, p[11 + 2 * i].xyz, padding, interval)) continue;
        interval = vec2(max(interval.x, minimum), min(interval.y, range));
        if (interval.y <= interval.x) continue;
        int slot = count;
        while (slot > 0 && intervals[slot - 1].x > interval.x)
        {
            intervals[slot] = intervals[slot - 1];
            instances[slot] = instances[slot - 1];
            --slot;
        }
        intervals[slot] = interval;
        instances[slot] = i;
        ++count;
    }

    float side = float(max(textureSize(reflectionProbe, 0).x / 3, 1));
    int queries = 0;
    float bestTravel = range + 1.0;
    float blockingTravel = range + 1.0;
    float blockingTolerance = 0.00025;
    float bestTolerance = 0.00025;
    float accumulatedQuality = 0.0;
    int bestInstance = -1;
    vec4 result = vec4(0.0);
    for (int box = 0; box < 8; ++box)
    {
        if (box >= count || intervals[box].x >= min(bestTravel, blockingTravel)) break;
        int id = instances[box];
        vec3 lower = p[10 + 2 * id].xyz, upper = p[11 + 2 * id].xyz;
        vec2 interval = intervals[box];
        vec3 size = upper - lower;
        bool thin = min(size.x, min(size.y, size.z)) < max(0.0008, footprint * 0.4);
        bool receiverBox = all(greaterThanEqual(point, lower - vec3(padding))) &&
            all(lessThanEqual(point, upper + vec3(padding)));
        vec2 physicalInterval;
        bool physicalCrossing = reflectionBox(start, direction, lower, upper, 0.0, physicalInterval);
        if (thin && receiverBox && !physicalCrossing) continue;
        vec2 seedInterval = physicalCrossing ?
            vec2(max(minimum, physicalInterval.x), min(range, physicalInterval.y)) : interval;
        if (seedInterval.y < seedInterval.x) seedInterval = interval;

        // Rank actual projected minor-axis resolution, rather than just distance or probe number.
        vec3 center = 0.5 * (lower + upper);
        vec3 scores = vec3(probeRating(0, center, size, point), probeRating(1, center, size, point), probeRating(2, center, size, point));
        ivec3 order = ivec3(0, 1, 2);
        if (scores.y > scores.x) { float s = scores.x; scores.x = scores.y; scores.y = s; int q = order.x; order.x = order.y; order.y = q; }
        if (scores.z > scores.y) { float s = scores.y; scores.y = scores.z; scores.z = s; int q = order.y; order.y = order.z; order.z = q; }
        if (scores.y > scores.x) { float s = scores.x; scores.x = scores.y; scores.y = s; int q = order.x; order.x = order.y; order.y = q; }
        int probeCount = 1 + (p[26].w > 0.5 ? 1 : 0) + (p[27].w > 0.5 ? 1 : 0);
        int attempts = probeCount == 1 ? 8 : 12;
        int seeds = attempts / (2 * probeCount);
        vec3 corrections = vec3(interval.x);
        bvec3 correctionValid = bvec3(false);
        // One shared search budget is interleaved across complementary views, not tripled.
        for (int iteration = 0; iteration < 12; ++iteration)
        {
            if (iteration >= attempts || queries >= 24) break;
            int rank = (iteration / 2) % probeCount;
            int probe = order[rank];
            bool correcting = (iteration & 1) != 0;
            if (correcting && !correctionValid[probe]) continue;
            if (!correcting) correctionValid[probe] = false;
            ++queries;
            int seed = (iteration / 2) / probeCount;
            float seedFraction = seeds == 2 ? float(seed) * 0.5 : float(seed) / float(max(seeds - 1, 1));
            // Use the actual unexpanded entry and an interior seed. Padded endpoints can both miss a thin mesh.
            float travel = correcting ? corrections[probe] : mix(seedInterval.x, seedInterval.y, seedFraction);
            vec3 rayPoint = start + direction * travel;
            vec3 lookup = rayPoint - probeCenter(probe);
            if (dot(lookup, lookup) < 1e-10) continue;
            vec3 surface;
            ivec3 location;
            vec4 data = probeSurface(probe, lookup, surface, location);
            if (data.a <= 0.0) continue;
            float along = dot(surface - start, direction);
            float pixelRadius = max(0.0004, data.a * 2.0 / side);
            float tolerance = max(pixelRadius * 1.25, footprint * 1.1);
            float residual = length(surface - (start + direction * along));
            float separation = dot(normal, surface - point);
            if (separation <= bias || any(lessThan(surface, lower - vec3(tolerance))) ||
                any(greaterThan(surface, upper + vec3(tolerance))))
                continue;
            corrections[probe] = clamp(along, interval.x, interval.y);
            correctionValid[probe] = true;

            vec3 planeNormal;
            float curvature;
            float planeConfidence = probePlane(probe, surface, location, lower, upper, tolerance, planeNormal, curvature);
            float planeTolerance = max(0.00025, min(pixelRadius * 0.35, footprint * 0.6 + 0.00025));
            bool hasPlane = planeConfidence > 0.001;
            if (hasPlane)
            {
                float denominator = dot(planeNormal, direction);
                if (abs(denominator) < 0.002) continue;
                // A grazing probe texel may cover many metres along a face. Intersect that real plane,
                // rather than requiring the texel center to lie on the receiver's reflection ray.
                along = dot(planeNormal, surface - start) / denominator;
                corrections[probe] = clamp(along, interval.x, interval.y);
            }
            if (along <= minimum || along < interval.x - tolerance ||
                along > interval.y + tolerance || (!hasPlane && residual >= tolerance))
                continue;
            vec3 correctedPoint = start + direction * along;
            if (any(lessThan(correctedPoint, lower - vec3(padding))) ||
                any(greaterThan(correctedPoint, upper + vec3(padding)))) continue;
            vec3 correctedSurface;
            ivec3 correctedLocation;
            if (queries >= 24) break;
            vec4 corrected = probeSurface(probe, correctedPoint - probeCenter(probe), correctedSurface, correctedLocation);
            ++queries;
            if (corrected.a <= 0.0 || any(lessThan(correctedSurface, lower - vec3(tolerance))) ||
                any(greaterThan(correctedSurface, upper + vec3(tolerance)))) continue;
            float geometricConfidence;
            float facing = thin ? 0.65 : 0.35;
            if (hasPlane)
            {
                // A plane fitted at the seed is only a tangent on a curved mesh. Re-anchor it at
                // the measured nearest surface and converge without stepping outside this instance.
                for (int converge = 0; converge < 2; ++converge)
                {
                    float error = abs(dot(planeNormal, correctedSurface - correctedPoint));
                    if (error <= planeTolerance * 0.5) break;
                    if (queries >= 24) break;
                    vec3 refinedNormal;
                    float refinedCurvature;
                    float refinedConfidence = probePlane(probe, correctedSurface, correctedLocation,
                        lower, upper, tolerance, refinedNormal, refinedCurvature);
                    float denominator = dot(refinedNormal, direction);
                    if (refinedConfidence <= 0.001 || abs(denominator) < 0.002) break;
                    float refinedAlong = dot(refinedNormal, correctedSurface - start) / denominator;
                    float trust = max(0.5 * (interval.y - interval.x), tolerance * 2.0);
                    if (abs(refinedAlong - along) > trust || refinedAlong <= minimum ||
                        refinedAlong < interval.x - padding || refinedAlong > interval.y + padding) break;
                    vec3 refinedPoint = start + direction * refinedAlong;
                    if (any(lessThan(refinedPoint, lower - vec3(padding))) ||
                        any(greaterThan(refinedPoint, upper + vec3(padding)))) break;
                    vec3 measuredSurface;
                    ivec3 measuredLocation;
                    vec4 measured = probeSurface(probe, refinedPoint - probeCenter(probe), measuredSurface, measuredLocation);
                    ++queries;
                    if (measured.a <= 0.0 || any(lessThan(measuredSurface, lower - vec3(tolerance))) ||
                        any(greaterThan(measuredSurface, upper + vec3(tolerance)))) break;
                    surface = correctedSurface;
                    location = correctedLocation;
                    planeNormal = refinedNormal;
                    planeConfidence = refinedConfidence;
                    curvature = refinedCurvature;
                    along = refinedAlong;
                    correctedPoint = refinedPoint;
                    correctedSurface = measuredSurface;
                    correctedLocation = measuredLocation;
                    corrected = measured;
                    corrections[probe] = clamp(along, interval.x, interval.y);
                }
                planeTolerance += curvature;
                // Check the nearest captured surface against the plane at its own bearing. A closer
                // foreground or a material silhouette cannot be hidden by a generous tangential tolerance.
                float planeError = abs(dot(planeNormal, correctedSurface - correctedPoint));
                if (planeError >= planeTolerance * 3.0) continue;
                float orientation = dot(planeNormal, -direction);
                if (thin) orientation = abs(orientation);
                facing = smoothstep(0.01, 0.20, orientation);
                geometricConfidence = planeConfidence *
                    (1.0 - smoothstep(planeTolerance, planeTolerance * 3.0, planeError));
            }
            else
            {
                if (abs(corrected.a - data.a) > tolerance * 2.0 ||
                    length(correctedSurface - correctedPoint) > tolerance * 1.5) continue;
                geometricConfidence = 1.0 - smoothstep(pixelRadius, max(tolerance, pixelRadius + 1e-5), residual);
                planeNormal = vec3(0.0);
            }
            data = corrected;
            // Plane error is a normal distance; compare probe hits using the corresponding ray distance.
            float travelTolerance = hasPlane ? planeTolerance / max(abs(dot(planeNormal, direction)), 0.10) : planeTolerance;
            float matchingTolerance = max(bestTolerance, travelTolerance);
            if (along > min(bestTravel, blockingTravel) + matchingTolerance) continue;
            if (hasPlane && geometricConfidence > 0.25 && along < blockingTravel)
            {
                blockingTravel = along;
                blockingTolerance = travelTolerance;
            }
            if (facing <= 0.001) continue;
            separation = dot(normal, correctedPoint - point);
            geometricConfidence *= smoothstep(bias, bias * 3.0 + footprint, separation) * facing;
            vec4 filtered = filteredProbe(probe, correctedPoint, data.a, tolerance, planeNormal, planeTolerance);
            float confidence = geometricConfidence * filtered.a *
                (1.0 - smoothstep(range * 0.70, range, along));
            if (confidence <= 0.001) continue;
            vec3 color = filtered.rgb;
            color *= 8.0 / max(8.0, max(color.r, max(color.g, color.b)));
            float quality = confidence * max(scores[rank], 0.05);
            if (bestInstance == id && abs(along - bestTravel) <= matchingTolerance)
            {
                result.rgb = (result.rgb * accumulatedQuality + color * quality) / max(accumulatedQuality + quality, 1e-5);
                result.a = max(result.a, confidence);
                accumulatedQuality += quality;
                bestTravel = min(bestTravel, along);
            }
            else if (along < bestTravel)
            {
                result = vec4(color, confidence);
                bestTravel = along;
                bestTolerance = travelTolerance;
                accumulatedQuality = quality;
                bestInstance = id;
            }
            if (rank == 0 && confidence > 0.92 &&
                (probeCount == 1 || along <= interval.x + max(padding * 1.5, pixelRadius * 0.75))) break;
        }
        if (queries >= 24) break;
    }
    // Only a verified captured surface blocks farther hits; a loose box or one occluded probe is not evidence.
    if (bestTravel > blockingTravel + max(bestTolerance, blockingTolerance)) return vec4(0.0);
    if (result.a > 0.001) nearestTravel = bestTravel;
    return result;
}

vec4 screenReflection(vec3 point, vec3 normal, float footprint, float roughness)
{
    float distance = length(point);
    float sharedFade = (1.0 - smoothstep(0.22, 0.58, roughness)) *
        (1.0 - smoothstep(8.0, 18.0, distance));
    if (p[8].x <= 0.001 || p[6].w < 0.5 || sharedFade <= 0.001 || footprint > 0.025)
        return vec4(0.0);
    vec3 direction = reflect(point / max(distance, 1e-5), normal);
    float bias = max(0.00015, footprint * 0.65);
    vec3 start = point + normal * bias + direction * max(bias, footprint * 1.25);
    float range = clamp(distance * 1.2, 0.12, 2.5);
    bool hasBounds = p[9].w > 0.5;
    const float probeRange = 2.5; // Probe visibility does not depend on the main camera's distance.
    vec2 bounds = vec2(0.0, range);
    if (hasBounds && !reflectionExtent(start, direction, max(0.0005, footprint * 1.75), probeRange, bounds))
        return vec4(0.0);

    float screenTravel;
    vec4 screen = screenReflectionTrace(point, normal, footprint, roughness, bounds, screenTravel);
    float screenWeight = clamp(screen.a / max(sharedFade, 1e-5), 0.0, 1.0);
    if (screenWeight > 0.98) return screen;
    bool exactOnly = p[8].w > 0.5;
    if (floatBitsToInt(p[8].y) > 0 && floatBitsToInt(p[8].z) > 1)
    {
        float geometryTravel;
        bool available;
        vec4 geometry = geometryReflection(start, direction, max(bias * 4.0, footprint * 2.5),
            probeRange, geometryTravel, available);
        if (available)
        {
            if (geometry.a <= 0.0) return vec4(0.0);
            vec3 color = geometry.rgb;
            // Approximate captures may supply detail only on this exact nearest surface, never through a wall.
            if (!exactOnly && hasBounds)
            {
                float probeTravel;
                vec4 detail = probeReflection(point, normal, start, direction, bias, footprint, probeRange, probeTravel);
                float agreement = 1.0 - smoothstep(0.00010, 0.00025, abs(probeTravel - geometryTravel));
                color = mix(color, detail.rgb, 0.35 * detail.a * agreement);
            }
            float screenTolerance = max(0.00015, footprint * 0.75);
            float sameSurface = 1.0 - smoothstep(screenTolerance, screenTolerance * 1.5, abs(screenTravel - geometryTravel));
            float trustedScreen = screenWeight * sameSurface;
            return vec4(mix(color, screen.rgb, trustedScreen),
                sharedFade * mix(geometry.a, 1.0, trustedScreen));
        }
    }
    if (!hasBounds || exactOnly) return screen;
    float probeTravel;
    vec4 probe = probeReflection(point, normal, start, direction, bias, footprint, probeRange, probeTravel);
    float probeWeight = probe.a * (1.0 - screenWeight);
    float coverage = screenWeight + probeWeight;
    return vec4((screen.rgb * screenWeight + probe.rgb * probeWeight) / max(coverage, 1e-5), coverage * sharedFade);
}
