vec3 relativeDepthPoint(vec2 sampleUv, float depth)
{
    float axialDistance = p[5].w / max(depth + p[5].z, 1e-10);
    return axialDistance * (p[3].xyz + (2.0 * sampleUv.x - 1.0) * p[1].xyz * p[1].w +
        (2.0 * sampleUv.y - 1.0) * p[2].xyz * p[2].w);
}

vec3 depthNormal(vec3 point, vec3 fallback, out float footprint)
{
    vec2 pixel = p[7].zw;
    vec2 leftUv = uv - vec2(pixel.x, 0.0), rightUv = uv + vec2(pixel.x, 0.0);
    vec2 topUv = uv - vec2(0.0, pixel.y), bottomUv = uv + vec2(0.0, pixel.y);
    float dl = textureLod(sceneDepth, leftUv, 0.0).r;
    float dr = textureLod(sceneDepth, rightUv, 0.0).r;
    float dt = textureLod(sceneDepth, topUv, 0.0).r;
    float db = textureLod(sceneDepth, bottomUv, 0.0).r;
    vec3 left = dl > 0.0 ? point - relativeDepthPoint(leftUv, dl) : vec3(1e8);
    vec3 right = dr > 0.0 ? relativeDepthPoint(rightUv, dr) - point : vec3(1e8);
    vec3 top = dt > 0.0 ? point - relativeDepthPoint(topUv, dt) : vec3(1e8);
    vec3 bottom = db > 0.0 ? relativeDepthPoint(bottomUv, db) - point : vec3(1e8);
    // One-sided differences stay on the foreground at silhouettes and model/ground contacts.
    vec3 dx = dot(left, left) < dot(right, right) ? left : right;
    vec3 dy = dot(top, top) < dot(bottom, bottom) ? top : bottom;
    footprint = max(length(dx), length(dy));
    vec3 n = cross(dx, dy);
    float magnitude = length(n);
    if (magnitude < 1e-12 || footprint > max(0.002, length(point) * 0.06))
        return fallback;
    n /= magnitude;
    return dot(n, point) > 0.0 ? -n : n;
}

vec2 reflectionUv(vec3 point)
{
    float z = dot(point, p[3].xyz);
    return 0.5 + 0.5 * vec2(dot(point, p[1].xyz) / (z * p[1].w),
        dot(point, p[2].xyz) / (z * p[2].w));
}

bool reflectionBox(vec3 origin, vec3 direction, vec3 lower, vec3 upper, float padding, out vec2 interval)
{
    vec3 inverse = mix(vec3(-1.0), vec3(1.0), greaterThanEqual(direction, vec3(0.0))) /
        max(abs(direction), vec3(1e-7));
    vec3 a = (lower - vec3(padding) - origin) * inverse;
    vec3 b = (upper + vec3(padding) - origin) * inverse;
    vec3 nearAxis = min(a, b), farAxis = max(a, b);
    interval = vec2(max(nearAxis.x, max(nearAxis.y, nearAxis.z)), min(farAxis.x, min(farAxis.y, farAxis.z)));
    return interval.y >= max(interval.x, 0.0);
}

bool reflectionExtent(vec3 origin, vec3 direction, float padding, float range, out vec2 extent)
{
    extent = vec2(1e20, -1.0);
    int count = clamp(int(p[9].w + 0.5), 0, 8);
    for (int i = 0; i < 8; ++i)
    {
        if (i >= count) break;
        if (p[10 + 2 * i].w < 0.5 || p[11 + 2 * i].w < 0.5) continue;
        vec2 interval;
        if (reflectionBox(origin, direction, p[10 + 2 * i].xyz, p[11 + 2 * i].xyz, padding, interval) &&
            interval.y > 0.0 && interval.x < range)
        {
            extent.x = min(extent.x, max(0.0, interval.x));
            extent.y = max(extent.y, min(range, interval.y));
        }
    }
    return extent.y > extent.x;
}

bool geometryBox(vec3 origin, vec3 inverseDirection, bvec3 parallel, vec3 lower, vec3 upper,
    float minimum, float maximum)
{
    float nearDistance = minimum, farDistance = maximum;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (parallel[axis])
        {
            if (origin[axis] < lower[axis] || origin[axis] > upper[axis]) return false;
        }
        else
        {
            float a = (lower[axis] - origin[axis]) * inverseDirection[axis];
            float b = (upper[axis] - origin[axis]) * inverseDirection[axis];
            // Conservative slab roundoff only; the actual triangle test is not enlarged.
            float guard = max(abs(a), abs(b)) * 8e-7 + 1e-7;
            nearDistance = max(nearDistance, min(a, b) - guard);
            farDistance = min(farDistance, max(a, b) + guard);
            if (nearDistance > farDistance) return false;
        }
    }
    return true;
}

vec3 geometryInverse(vec3 direction)
{
    return vec3(direction.x == 0.0 ? 0.0 : 1.0 / direction.x,
        direction.y == 0.0 ? 0.0 : 1.0 / direction.y,
        direction.z == 0.0 ? 0.0 : 1.0 / direction.z);
}

vec4 geometryData(int address)
{
    if (address < rayGeometry.length()) return rayGeometry[address];
    return rayGeometryPage1[address - rayGeometry.length()];
}

vec4 instanceData(int address)
{
    if (address < rayInstances.length()) return rayInstances[address];
    return rayInstancesPage1[address - rayInstances.length()];
}

bool geometryTriangle(int triangle, vec3 origin, ivec3 axes, vec3 shear,
    float minimum, float maximum, out float travel, out vec3 localNormal, out int material)
{
    vec4 first = geometryData(triangle);
    vec3 a = first.xyz - origin;
    vec3 b = geometryData(triangle + 1).xyz - origin;
    vec3 c = geometryData(triangle + 2).xyz - origin;
    // Watertight sheared edge functions use the same arithmetic on a shared edge.
    // No determinant epsilon and no back-face rejection: small triangles and thin sheets remain real geometry.
    precise float ax = a[axes.x] - shear.x * a[axes.z];
    precise float ay = a[axes.y] - shear.y * a[axes.z];
    precise float bx = b[axes.x] - shear.x * b[axes.z];
    precise float by = b[axes.y] - shear.y * b[axes.z];
    precise float cx = c[axes.x] - shear.x * c[axes.z];
    precise float cy = c[axes.y] - shear.y * c[axes.z];
    precise float u = cx * by - cy * bx;
    precise float v = ax * cy - ay * cx;
    precise float w = bx * ay - by * ax;
    if (min(u, min(v, w)) < 0.0 && max(u, max(v, w)) > 0.0) return false;
    precise float determinant = u + v + w;
    if (determinant == 0.0) return false;
    precise float az = a[axes.z] * shear.z;
    precise float bz = b[axes.z] * shear.z;
    precise float cz = c[axes.z] * shear.z;
    precise float numerator = u * az + v * bz + w * cz;
    travel = numerator / determinant;
    if (!(travel > minimum && travel < maximum)) return false;
    localNormal = cross(b - a, c - a);
    material = floatBitsToInt(first.w);
    return true;
}

vec4 geometryReflection(vec3 start, vec3 direction, float minimum, float range,
    out float nearestTravel, out bool available)
{
    nearestTravel = range;
    available = false;
    int count = floatBitsToInt(p[8].y);
    int dataCount = floatBitsToInt(p[8].z);
    if (count <= 0 || dataCount < 2 || count > max((rayInstances.length() + rayInstancesPage1.length() - 3) / 6, 0) ||
        dataCount > rayGeometry.length() + rayGeometryPage1.length()) return vec4(0.0);
    available = true;
    vec3 origin = start - p[9].xyz;
    vec3 worldInverse = geometryInverse(direction);
    bvec3 worldParallel = equal(direction, vec3(0.0));
    int material = -1;
    vec3 normal = vec3(0.0);
    for (int instance = 0; instance < count; ++instance)
    {
        int record = 3 + 6 * instance;
        vec4 lower = instanceData(record), upper = instanceData(record + 1);
        if (!geometryBox(origin, worldInverse, worldParallel, lower.xyz, upper.xyz, minimum, nearestTravel)) continue;
        int root = floatBitsToInt(lower.w), end = floatBitsToInt(upper.w);
        if (root < 0 || root + 1 >= dataCount || end <= root || end > dataCount)
        {
            available = false;
            return vec4(0.0);
        }
        vec4 anchor = instanceData(record + 2);
        vec3 row0 = instanceData(record + 3).xyz;
        vec3 row1 = instanceData(record + 4).xyz;
        vec3 row2 = instanceData(record + 5).xyz;
        vec3 offset = origin - anchor.xyz;
        vec3 localOrigin = vec3(dot(row0, offset), dot(row1, offset), dot(row2, offset));
        // Do not normalize: the local affine ray retains the original world-kilometre parameter t.
        vec3 localDirection = vec3(dot(row0, direction), dot(row1, direction), dot(row2, direction));
        vec3 inverse = geometryInverse(localDirection);
        bvec3 parallel = equal(localDirection, vec3(0.0));
        vec3 magnitude = abs(localDirection);
        int z = magnitude.x > magnitude.y ? (magnitude.x > magnitude.z ? 0 : 2) : (magnitude.y > magnitude.z ? 1 : 2);
        if (localDirection[z] == 0.0) continue;
        int x = (z + 1) % 3, y = (x + 1) % 3;
        if (localDirection[z] < 0.0) { int swapAxis = x; x = y; y = swapAxis; }
        ivec3 axes = ivec3(x, y, z);
        vec3 shear = vec3(localDirection[x], localDirection[y], 1.0) / localDirection[z];
        int node = root;
        // Every valid visit advances by at least two vec4s; escape links remove the traversal stack.
        int budget = (end - root) / 2;
        for (int visit = 0; visit < budget && node + 1 < end; ++visit)
        {
            vec4 lo = geometryData(node), hi = geometryData(node + 1);
            int escape = floatBitsToInt(lo.w), faces = int(hi.w + 0.5);
            if (escape <= node || escape > end || faces < 0 || faces > 8 ||
                (faces > 0 && node + 2 + 3 * faces > escape))
            {
                available = false;
                return vec4(0.0);
            }
            if (!geometryBox(localOrigin, inverse, parallel, lo.xyz, hi.xyz, minimum, nearestTravel))
            {
                node = escape;
                continue;
            }
            if (faces == 0)
            {
                node += 2;
                continue;
            }
            for (int face = 0; face < 8; ++face)
            {
                if (face >= faces) break;
                int triangle = node + 2 + face * 3;
                float travel;
                vec3 localNormal;
                int candidateMaterial;
                if (geometryTriangle(triangle, localOrigin, axes, shear, minimum, nearestTravel, travel, localNormal, candidateMaterial))
                {
                    if (candidateMaterial < 0 || candidateMaterial > dataCount - 3)
                    {
                        available = false;
                        return vec4(0.0);
                    }
                    nearestTravel = travel;
                    material = candidateMaterial;
                    normal = (row0 * localNormal.x + row1 * localNormal.y + row2 * localNormal.z) * anchor.w;
                }
            }
            node = escape;
        }
    }
    if (material < 0) return vec4(0.0); // A complete geometry miss is authoritative, not a probe hole.
    float scale = max(abs(normal.x), max(abs(normal.y), abs(normal.z)));
    if (scale <= 0.0) return vec4(0.0);
    normal = normalize(normal / scale);
    if (dot(normal, direction) > 0.0) normal = -normal;
    float nl = max(dot(normal, instanceData(0).xyz), 0.0);
    vec3 radiance = geometryData(material).xyz * instanceData(1).xyz * (nl / PI) +
        geometryData(material + 1).xyz * instanceData(2).xyz + geometryData(material + 2).xyz;
    return vec4(max(radiance, vec3(0.0)), 1.0 - smoothstep(range * 0.70, range, nearestTravel));
}
