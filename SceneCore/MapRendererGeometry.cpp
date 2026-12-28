#include "MapRendererInternal.h"
#include "SceneTraversal.h"
#include "RenderData.h"
#include "ProjectTerrain.h"
#include "LocalGeometry.h"

namespace MapRendererDetail
{
vsg::ref_ptr<vsg::Node> TakeGeometry(const vsg::ref_ptr<vsg::Node>& node)
{
    if(auto* group = node ? node->cast<vsg::StateGroup>() : nullptr; group && !group->children.empty())
    {
        return group->children.front();
    }
    return node;
}

vsg::ref_ptr<vsg::Node> CreateTexturedEllipsoid(double equator, double polar, vsg::ref_ptr<vsg::Data> texture, const SceneColor& color)
{
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    if(texture)
    {
        state.image = texture;
    }
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, texture ? SceneColor(1.0f, 1.0f, 1.0f, color.fA) : color, 0.04f, 0.62f, false);

    constexpr uint32_t kColumns = 64;
    constexpr uint32_t kRows = 32;
    const uint32_t vertexCount = (kColumns + 1) * (kRows + 1);
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    const SceneColor fillColor = texture ? SceneColor(1.0f, 1.0f, 1.0f, color.fA) : color;
    const vsg::vec4 fill(fillColor.fR, fillColor.fG, fillColor.fB, fillColor.fA);
    for(uint32_t r = 0; r <= kRows; ++r)
    {
        const double v = static_cast<double>(r) / kRows;
        const double lat = vsg::PI * (v - 0.5);
        for(uint32_t c = 0; c <= kColumns; ++c)
        {
            const double u = static_cast<double>(c) / kColumns;
            const double lon = 2.0 * vsg::PI * u;
            const vsg::dvec3 dir(std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat));
            const uint32_t i = r * (kColumns + 1) + c;
            (*vertices)[i] = vsg::vec3(static_cast<float>(dir.x * equator), static_cast<float>(dir.y * equator), static_cast<float>(dir.z * polar));
            (*normals)[i] = vsg::vec3(static_cast<float>(dir.x), static_cast<float>(dir.y), static_cast<float>(dir.z));
            (*texcoords)[i] = vsg::vec2(static_cast<float>(u), static_cast<float>(1.0 - v));
            (*colors)[i] = fill;
        }
    }
    auto indices = vsg::uintArray::create(kColumns * kRows * 6);
    uint32_t cursor = 0;
    for(uint32_t r = 0; r < kRows; ++r)
    {
        for(uint32_t c = 0; c < kColumns; ++c)
        {
            const uint32_t a = r * (kColumns + 1) + c;
            const uint32_t b = a + 1;
            const uint32_t d = a + kColumns + 1;
            const uint32_t e = d + 1;
            (*indices)[cursor++] = a;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = d;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = e;
            (*indices)[cursor++] = d;
        }
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    return group;
}

vsg::ref_ptr<vsg::Node> CreateCoverMesh(const CoverInfo& info, const SceneColor& minColor, const SceneColor& maxColor,
                                     const ProjectTerrain* terrain, const std::vector<uint32_t>* coverIndices)
{
    if(info.nXNum < 2 || info.nYNum < 2 ||
       static_cast<std::size_t>(info.nXNum) * static_cast<std::size_t>(info.nYNum) != info.vPosInfo.size())
    {
        return {};
    }
    bool northFirst = true;
    if(terrain)
    {
        const auto& grid = terrain->Grid();
        const auto reject = []
        {
            qWarning() << "Engineering cover requires a grid aligned to the engineering terrain; cover omitted";
            return vsg::ref_ptr<vsg::Node>{};
        };
        if(info.nXNum != grid.columns || info.nYNum != grid.rows) return reject();
        const double north = grid.southCenter + (grid.rows - 1) * grid.latitudeStep;
        const double tolerance = std::min(grid.longitudeStep, grid.latitudeStep) * 1e-6;
        northFirst = std::abs(info.vPosInfo.front().dY - north) <= tolerance;
        for(std::uint32_t row = 0; row < grid.rows; ++row)
            for(std::uint32_t col = 0; col < grid.columns; ++col)
            {
                const auto& sample = info.vPosInfo[std::size_t(row) * grid.columns + col];
                const double lat = northFirst ? north - row * grid.latitudeStep : grid.southCenter + row * grid.latitudeStep;
                if(!std::isfinite(sample.dX) || !std::isfinite(sample.dY) ||
                   std::abs(sample.dX - (grid.westCenter + col * grid.longitudeStep)) > tolerance ||
                   std::abs(sample.dY - lat) > tolerance) return reject();
            }
    }
    const bool interpolate = std::isfinite(info.dMin) && std::isfinite(info.dMax) && info.dMax > info.dMin;
    const uint32_t vertexCount = static_cast<uint32_t>(info.vPosInfo.size());
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    std::vector<bool> valid(vertexCount, true);
    const auto origin = terrain ? terrain->Origin() : vsg::dvec3(0.0, 0.0, 0.0);
    for(uint32_t i = 0; i < vertexCount; ++i)
    {
        const auto sampleIndex = terrain && !northFirst
            ? (static_cast<uint32_t>(info.nYNum) - 1 - i / info.nXNum) * info.nXNum + i % info.nXNum : i;
        const auto& sample = info.vPosInfo[sampleIndex];
        const double height = terrain ? terrain->Grid().elevations[i] : SampleTerrainHeight(sample.dX, sample.dY);
        valid[i] = std::isfinite(height) && std::isfinite(sample.dValue);
        if(!valid[i])
        {
            (*vertices)[i] = vsg::vec3(0.0f, 0.0f, 0.0f);
            (*normals)[i] = vsg::vec3(0.0f, 0.0f, 1.0f);
            (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
            (*colors)[i] = vsg::vec4(0.0f, 0.0f, 0.0f, 0.0f);
            continue;
        }
        // A display-only 2 cm offset avoids coincident triangles; samples and
        // engineering calculations retain the unmodified signed source height.
        const auto ecef = terrain ? origin + vsg::dvec3(terrain->Vertices()[i]) : GeoMath::GeodeticToEcef(sample.dX, sample.dY, height);
        const auto n = vsg::normalize(ecef);
        const auto local = ecef - origin + n * (terrain ? 0.02 : 0.0);
        (*vertices)[i] = vsg::vec3(static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z));
        (*normals)[i] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        SceneColor color = maxColor;
        if(interpolate)
        {
            double fraction = 0.0;
            if(sample.dValue >= info.dMax) fraction = 1.0;
            else if(sample.dValue > info.dMin)
            {
                const double range = info.dMax - info.dMin;
                fraction = std::isfinite(range) ? (sample.dValue - info.dMin) / range
                                               : (sample.dValue * 0.5 - info.dMin * 0.5) / (info.dMax * 0.5 - info.dMin * 0.5);
                fraction = std::clamp(fraction, 0.0, 1.0);
            }
            color.fR = static_cast<float>((1.0 - fraction) * minColor.fR + fraction * maxColor.fR);
            color.fG = static_cast<float>((1.0 - fraction) * minColor.fG + fraction * maxColor.fG);
            color.fB = static_cast<float>((1.0 - fraction) * minColor.fB + fraction * maxColor.fB);
            color.fA = static_cast<float>((1.0 - fraction) * minColor.fA + fraction * maxColor.fA);
        }
        (*colors)[i] = vsg::vec4(color.fR, color.fG, color.fB, color.fA);
    }
    const uint32_t cols = static_cast<uint32_t>(info.nXNum);
    const uint32_t rows = static_cast<uint32_t>(info.nYNum);
    std::vector<uint32_t> triangles;
    triangles.reserve((cols - 1) * (rows - 1) * 6);
    const auto append = [&](uint32_t a, uint32_t b, uint32_t c)
    {
        if(!valid[a] || !valid[b] || !valid[c]) return;
        if(terrain && vsg::dot(vsg::cross((*vertices)[b] - (*vertices)[a], (*vertices)[c] - (*vertices)[a]), (*normals)[a]) < 0.0f)
            std::swap(b, c);
        triangles.insert(triangles.end(), {a, b, c});
    };
    if(terrain)
    {
        // Use the exact authoritative topology, including its diagonal and
        // NoData holes. A different cover grid never invents new terrain faces.
        const auto& source = coverIndices ? *coverIndices : terrain->Indices();
        for(std::size_t i = 0; i < source.size(); i += 3) append(source[i], source[i + 1], source[i + 2]);
    }
    else for(uint32_t r = 0; r + 1 < rows; ++r)
    {
        for(uint32_t c = 0; c + 1 < cols; ++c)
        {
            const uint32_t a = r * cols + c;
            const uint32_t b = a + 1;
            const uint32_t d = a + cols;
            const uint32_t e = d + 1;
            append(a, b, d);
            append(b, e, d);
        }
    }
    if(triangles.empty()) return {};
    auto indices = vsg::uintArray::create(triangles.size());
    std::copy(triangles.begin(), triangles.end(), indices->begin());
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    state.two_sided = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 0.8f, true);
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    if(terrain)
    {
        for(auto& command : group->stateCommands)
        {
            if(auto binding = command.cast<vsg::BindGraphicsPipeline>())
            {
                const auto& pipeline = binding->pipeline;
                auto states = pipeline->pipelineStates;
                for(auto& pipelineState : states)
                {
                    if(auto depth = pipelineState.cast<vsg::DepthStencilState>())
                    {
                        auto localDepth = vsg::DepthStencilState::create(*depth);
                        // A globe-scale orthographic clip range rounds the
                        // 2 cm lift to its terrain face's exact depth. Equality
                        // is valid for a draped layer; nearer opaque geometry
                        // must still occlude it. Never mutate the shared state.
                        localDepth->depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
                        pipelineState = localDepth;
                    }
                }
                command = vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(
                    pipeline->layout, pipeline->stages, states, pipeline->subpass));
            }
        }
        auto transform = vsg::MatrixTransform::create(vsg::translate(origin));
        transform->addChild(group);
        return transform;
    }
    return group;
}

vsg::dvec3 ToEcef(const ScenePos& pos)
{
    return GeoMath::GeodeticToEcef(pos.dX, pos.dY, pos.dZ);
}

vsg::vec4 ToColor(const SceneColor& color)
{
    return vsg::vec4(color.fR, color.fG, color.fB, color.fA);
}

vsg::ref_ptr<vsg::Node> CreateColorSphere(const vsg::dvec3& center, float radius, const SceneColor& color)
{
    if(!LocalGeometry::Finite(center) || !std::isfinite(radius) || radius <= 0.0f) return {};
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    vsg::GeometryInfo geom;
    geom.position = vsg::vec3(0.0f, 0.0f, 0.0f);
    geom.dx.set(radius * 2.0f, 0.0f, 0.0f);
    geom.dy.set(0.0f, radius * 2.0f, 0.0f);
    geom.dz.set(0.0f, 0.0f, radius * 2.0f);
    geom.color = ToColor(color);
    auto sphere = builder->createSphere(geom, state);
    if(!sphere) return {};
    ApplyPbrMaterial(sphere, color, 0.10f, 0.42f, false);
    // Screen-sized points already supply a double billboard transform.
    if(center.x == 0.0 && center.y == 0.0 && center.z == 0.0) return sphere;
    auto transform = vsg::MatrixTransform::create();
    transform->matrix = vsg::translate(center);
    transform->addChild(sphere);
    return transform;
}

template<class Position>
vsg::ref_ptr<vsg::Node> BuildRibbon(size_t count, Position position, float width, const SceneColor& color,
                                    float metallic, float roughness, bool emissive, bool localCoordinates = false)
{
    if(count < 2)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, metallic, roughness, emissive);
    for(size_t i = 0; i + 1 < count; ++i)
    {
        const auto a = position(i);
        const auto b = position(i + 1);
        if(localCoordinates)
        {
            LocalGeometry::Segment segment;
            if(!LocalGeometry::MakeSegment(a, b, width, segment)) continue;
            vsg::GeometryInfo geom;
            geom.position = vsg::vec3(0.0f, 0.0f, 0.0f);
            geom.dx = segment.across;
            geom.dy = segment.up;
            geom.dz = segment.delta;
            geom.color = ToColor(color);
            if(auto cylinder = builder->createCylinder(geom, state))
            {
                auto transform = vsg::MatrixTransform::create();
                transform->matrix = vsg::translate(segment.origin);
                // Strip only the Builder material; preserve our double transform.
                transform->addChild(TakeGeometry(cylinder));
                group->addChild(transform);
            }
            continue;
        }
        const auto delta = b - a;
        const double length = vsg::length(delta);
        if(length < 1.0)
        {
            continue;
        }
        const auto center = (a + b) * 0.5;
        auto side = vsg::cross(vsg::normalize(delta), vsg::normalize(center));
        if(vsg::length(side) < 1.0e-6)
        {
            side = vsg::dvec3(1.0, 0.0, 0.0);
        }
        side = vsg::normalize(side);
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z));
        geom.dx = vsg::vec3(static_cast<float>(side.x * width), static_cast<float>(side.y * width), static_cast<float>(side.z * width));
        geom.dy = geom.dx;
        geom.dz = vsg::vec3(static_cast<float>(delta.x), static_cast<float>(delta.y), static_cast<float>(delta.z));
        geom.color = ToColor(color);
        if(auto cylinder = builder->createCylinder(geom, state))
        {
            group->addChild(TakeGeometry(cylinder));
        }
    }
    return group->children.empty() ? vsg::ref_ptr<vsg::Node>{} : vsg::ref_ptr<vsg::Node>(group);
}

vsg::ref_ptr<vsg::Node> CreateEcefRibbon(const std::vector<vsg::dvec3>& points, float width, const SceneColor& color)
{
    return BuildRibbon(points.size(), [&](size_t i) { return points[i]; }, width, color, 0.18f, 0.38f, true);
}

vsg::ref_ptr<vsg::Node> CreateRibbon(const std::vector<ScenePos>& points, float width, const SceneColor& color)
{
    return BuildRibbon(points.size(), [&](size_t i) { return ToEcef(points[i]); }, width, color, 0.08f, 0.46f, false, true);
}

vsg::ref_ptr<vsg::Data> CreateRgbaTexture(const QImage& picture)
{
    return ConvertRgbaImage(picture);
}

vsg::ref_ptr<vsg::Node> CreatePbrTexturedQuad(const vsg::dvec3& origin,
                                             const vsg::dvec3& dx,
                                             const vsg::dvec3& dy,
                                             vsg::ref_ptr<vsg::Data> texture,
                                             const SceneColor& tint,
                                             bool emissive)
{
    if(!texture)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    state.two_sided = true;
    state.image = texture;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, tint, 0.0f, 0.85f, emissive);
    vsg::GeometryInfo geom;
    geom.position = vsg::vec3(static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z));
    geom.dx = vsg::vec3(static_cast<float>(dx.x), static_cast<float>(dx.y), static_cast<float>(dx.z));
    geom.dy = vsg::vec3(static_cast<float>(dy.x), static_cast<float>(dy.y), static_cast<float>(dy.z));
    geom.color = ToColor(tint);
    if(auto quad = builder->createQuad(geom, state))
    {
        group->addChild(TakeGeometry(quad));
    }
    return group->children.empty() ? vsg::ref_ptr<vsg::Node>{} : vsg::ref_ptr<vsg::Node>(group);
}

vsg::ref_ptr<vsg::Node> CreateFill(const std::vector<ScenePos>& points, const SceneColor& color)
{
    std::vector<vsg::dvec3> ecef;
    ecef.reserve(points.size());
    for(const auto& point : points) ecef.push_back(ToEcef(point));
    LocalGeometry::Polygon polygon;
    if(!LocalGeometry::Triangulate(ecef, polygon)) return {};
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    state.two_sided = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, 0.02f, 0.70f, false);

    const auto origin = polygon.origin;
    const uint32_t vertexCount = static_cast<uint32_t>(polygon.vertices.size());
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    const auto fill = ToColor(color);
    for(uint32_t i = 0; i < vertexCount; ++i)
    {
        (*vertices)[i] = polygon.vertices[i];
        const auto n = vsg::normalize(origin + vsg::dvec3(polygon.vertices[i]));
        (*normals)[i] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = fill;
    }
    auto indices = vsg::uintArray::create(polygon.indices.size());
    std::copy(polygon.indices.begin(), polygon.indices.end(), indices->begin());
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);

    auto transform = vsg::MatrixTransform::create();
    transform->matrix = vsg::translate(origin);
    transform->addChild(group);
    return transform;
}

vsg::ref_ptr<vsg::Node> CreateSensorFrustum(const std::vector<vsg::vec3>& base, const SceneColor& color)
{
    if(base.size() < 3)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    state.two_sided = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, 0.12f, 0.40f, true);

    const uint32_t count = static_cast<uint32_t>(base.size());
    const uint32_t apex = count;
    const uint32_t capCenter = count + 1;
    auto vertices = vsg::vec3Array::create(count + 2);
    auto normals = vsg::vec3Array::create(count + 2);
    auto texcoords = vsg::vec2Array::create(count + 2);
    auto colors = vsg::vec4Array::create(count + 2);
    vsg::vec3 center(0.0f, 0.0f, 0.0f);
    for(uint32_t i = 0; i < count; ++i)
    {
        center += base[i];
    }
    center = center / static_cast<float>(count);
    const auto fill = ToColor(color);
    for(uint32_t i = 0; i < count; ++i)
    {
        (*vertices)[i] = base[i];
        (*normals)[i] = vsg::normalize(base[i] - center + vsg::vec3(0.0f, 0.0f, 1.0e-3f));
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = fill;
    }
    (*vertices)[apex] = vsg::vec3(0.0f, 0.0f, 0.0f);
    (*normals)[apex] = vsg::vec3(0.0f, 0.0f, -1.0f);
    (*vertices)[capCenter] = center;
    (*normals)[capCenter] = vsg::vec3(0.0f, 0.0f, 1.0f);
    for(uint32_t i : {apex, capCenter})
    {
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = fill;
    }

    auto indices = vsg::uintArray::create(count * 6);
    uint32_t cursor = 0;
    for(uint32_t i = 0; i < count; ++i)
    {
        const uint32_t next = (i + 1) % count;
        (*indices)[cursor++] = apex;
        (*indices)[cursor++] = i;
        (*indices)[cursor++] = next;
        (*indices)[cursor++] = capCenter;
        (*indices)[cursor++] = next;
        (*indices)[cursor++] = i;
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    return group;
}

void AttachChild(RenderNodeRegistry& nodes, vsg::Group* parent, ISceneNode* child)
{
    if(!parent || !child)
    {
        return;
    }
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(child))
    {
        if(auto* node = nodes.Group(osg))
        {
            parent->addChild(vsg::ref_ptr<vsg::Node>(node));
        }
    }
}
}

using namespace MapRendererDetail;

void VisibilityRenderer::MatchFlatRegions(ISceneNode* root)
{
    if(!m_flatRoot || !root)
    {
        return;
    }
    const auto revision = SceneTree::RenderMatchIndex::Revision(SceneTree::MatchKind::Flat);
    if(m_flatRevision == revision && m_flatReady) return;
    m_flatRevision = revision;
    m_flatReady = true;
    std::string signature;
    std::vector<FlatArea> holes;
    std::unordered_set<ISceneNode*> visited;
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* node)
    {
        if(!node || !SceneTree::RenderMatchIndex::Contains(node, SceneTree::MatchKind::Flat) || !m_plots.LocalVisible(node) || !visited.insert(node).second)
        {
            return;
        }
        if(auto* common = node->AsCommonSceneNode())
        {
            if(auto* store = NodeAbilityStore::Of(common))
            {
                if(auto* flat = dynamic_cast<CFlatAbility*>(store->Flat()))
                {
                    for(const auto& item : flat->Holes())
                    {
                        holes.push_back(item.second);
                        for(const auto& corner : {item.second.stLeftUp, item.second.stRightUp,
                                                  item.second.stRightDown, item.second.stLeftDown})
                            for(const double coordinate : {corner.dX, corner.dY, corner.dZ})
                                signature.append(reinterpret_cast<const char*>(&coordinate), sizeof(coordinate));
                    }
                }
            }
        }
        for(auto* child : SceneTree::RenderMatchIndex::Children(node, SceneTree::MatchKind::Flat)) collect(child);
    };
    collect(root);
    if(signature == m_appliedFlatSignature)
    {
        return;
    }
    m_appliedFlatSignature = signature;
    m_flatRoot->children.clear();
    for(const auto& hole : holes)
    {
        const double height = 0.25 * (hole.stLeftUp.dZ + hole.stRightUp.dZ + hole.stRightDown.dZ + hole.stLeftDown.dZ);
        ScenePos lu = hole.stLeftUp; lu.dZ = height;
        ScenePos ru = hole.stRightUp; ru.dZ = height;
        ScenePos rd = hole.stRightDown; rd.dZ = height;
        ScenePos ld = hole.stLeftDown; ld.dZ = height;
        std::vector<ScenePos> quadPos{lu, ru, rd, ld};
        if(auto fill = CreateFill(quadPos, SceneColor(0.42f, 0.46f, 0.38f, 0.92f)))
        {
            m_flatRoot->addChild(fill);
        }
    }
    m_compileNeeded = true;
}

void MapRendererDetail::SyncGroup(RenderNodeRegistry& nodes, bool& compileNeeded, vsg::Group* parent, std::span<ISceneNode* const> children, vsg::Node* keepFirst)
{
    compileNeeded |= nodes.SyncGroup(parent, children, keepFirst);
}
