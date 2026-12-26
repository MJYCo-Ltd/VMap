#include "MapRendererInternal.h"
#include "SceneConstants.h"
#include "RenderData.h"
#include <cstdio>

namespace MapRendererDetail
{
vsg::dvec3 RotateJ2000(const vsg::dvec3& j2000, const Math::CMatrix& matrix)
{
    if(matrix.Row() < 3 || matrix.Col() < 3) return j2000;
    return vsg::normalize(TransformJ2000(j2000, matrix));
}

vsg::ref_ptr<vsg::Node> CreateStarQuads(const std::vector<vsg::dvec3>& dirs,
                                       const std::vector<vsg::vec4>& colors,
                                       const std::vector<float>& sizes,
                                       double radius)
{
    if(dirs.empty())
    {
        return {};
    }
    const uint32_t count = static_cast<uint32_t>(dirs.size());
    auto vertices = vsg::vec3Array::create(count * 4);
    auto normals = vsg::vec3Array::create(count * 4);
    auto texcoords = vsg::vec2Array::create(count * 4);
    auto colorsOut = vsg::vec4Array::create(count * 4);
    auto indices = vsg::uintArray::create(count * 6);
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto n = vsg::normalize(dirs[i]);
        vsg::dvec3 t = vsg::cross(n, vsg::dvec3(0.0, 0.0, 1.0));
        if(vsg::length(t) < 1e-6)
        {
            t = vsg::cross(n, vsg::dvec3(1.0, 0.0, 0.0));
        }
        t = vsg::normalize(t);
        const auto b = vsg::normalize(vsg::cross(n, t));
        const double size = static_cast<double>(sizes[i]) * radius;
        const vsg::dvec3 c = n * radius;
        const vsg::dvec3 corners[4] = {
            c - t * size - b * size,
            c + t * size - b * size,
            c + t * size + b * size,
            c - t * size + b * size
        };
        const uint32_t base = i * 4;
        for(uint32_t k = 0; k < 4; ++k)
        {
            (*vertices)[base + k] = vsg::vec3(static_cast<float>(corners[k].x),
                                              static_cast<float>(corners[k].y),
                                              static_cast<float>(corners[k].z));
            (*normals)[base + k] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
            (*texcoords)[base + k] = vsg::vec2(0.0f, 0.0f);
            (*colorsOut)[base + k] = colors[i];
        }
        const uint32_t idx = i * 6;
        (*indices)[idx + 0] = base + 0;
        (*indices)[idx + 1] = base + 1;
        (*indices)[idx + 2] = base + 2;
        (*indices)[idx + 3] = base + 0;
        (*indices)[idx + 4] = base + 2;
        (*indices)[idx + 5] = base + 3;
    }

    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colorsOut});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;

    auto group = CreateSkyStateGroup();
    group->addChild(draw);
    return group;
}

vsg::ref_ptr<vsg::Node> CreateSkyLines(const std::vector<std::pair<vsg::dvec3, vsg::dvec3>>& segments, double radius, double halfWidth, const vsg::vec4& color = vsg::vec4(0.10f, 0.18f, 0.28f, 1.0f))
{
    if(segments.empty())
    {
        return {};
    }
    const uint32_t count = static_cast<uint32_t>(segments.size());
    auto vertices = vsg::vec3Array::create(count * 4);
    auto normals = vsg::vec3Array::create(count * 4);
    auto texcoords = vsg::vec2Array::create(count * 4);
    auto colors = vsg::vec4Array::create(count * 4);
    auto indices = vsg::uintArray::create(count * 6);
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto a = vsg::normalize(segments[i].first) * radius;
        const auto b = vsg::normalize(segments[i].second) * radius;
        auto dir = b - a;
        auto side = vsg::cross(vsg::normalize(a + b), dir);
        if(vsg::length(side) < 1e-8)
        {
            side = vsg::dvec3(1.0, 0.0, 0.0);
        }
        side = vsg::normalize(side) * halfWidth;
        const vsg::dvec3 corners[4] = {a - side, a + side, b + side, b - side};
        const uint32_t base = i * 4;
        for(uint32_t k = 0; k < 4; ++k)
        {
            (*vertices)[base + k] = vsg::vec3(static_cast<float>(corners[k].x),
                                              static_cast<float>(corners[k].y),
                                              static_cast<float>(corners[k].z));
            (*normals)[base + k] = vsg::vec3(0.0f, 0.0f, 1.0f);
            (*texcoords)[base + k] = vsg::vec2(0.0f, 0.0f);
            (*colors)[base + k] = color;
        }
        const uint32_t idx = i * 6;
        (*indices)[idx + 0] = base + 0;
        (*indices)[idx + 1] = base + 1;
        (*indices)[idx + 2] = base + 2;
        (*indices)[idx + 3] = base + 0;
        (*indices)[idx + 4] = base + 2;
        (*indices)[idx + 5] = base + 3;
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    auto group = CreateSkyStateGroup();
    group->addChild(draw);
    return group;
}

vsg::dmat4 ToVsgMatrix(const Math::CMatrix& matrix)
{
    vsg::dmat4 result(1.0);
    if(matrix.Row() < 3 || matrix.Col() < 3)
    {
        return result;
    }
    for(int row = 0; row < 3; ++row)
    {
        for(int col = 0; col < 3; ++col)
        {
            result(col, row) = matrix(static_cast<unsigned int>(row), static_cast<unsigned int>(col));
        }
    }
    return result;
}

vsg::ref_ptr<vsg::Node> CreateMilkywaySphere(double radius, const Math::CMatrix& rotation, const QImage& image)
{
    if(image.isNull())
    {
        return {};
    }
    auto tex = ConvertRgbaImage(image, VK_FORMAT_R8G8B8A8_SRGB, false, true);

    auto builder = CreatePbrBuilder();
    builder->shaderSet = SkyShaderSet();
    vsg::GeometryInfo geom;
    geom.dx = vsg::vec3(2.0f, 0.0f, 0.0f);
    geom.dy = vsg::vec3(0.0f, 2.0f, 0.0f);
    geom.dz = vsg::vec3(0.0f, 0.0f, 2.0f);
    geom.color = vsg::vec4(0.025f, 0.025f, 0.025f, 1.0f);
    vsg::StateInfo state;
    state.lighting = false;
    state.image = tex;
    state.two_sided = true;
    auto sphere = builder->createSphere(geom, state);
    if(!sphere)
    {
        return {};
    }

    auto rotate = vsg::MatrixTransform::create(ToVsgMatrix(rotation));
    rotate->addChild(sphere);
    auto scale = vsg::MatrixTransform::create(vsg::scale(radius, radius, radius));
    scale->addChild(rotate);
    return scale;
}
}

using namespace MapRendererDetail;

namespace
{
class EyeLockedSky : public vsg::Inherit<vsg::Group, EyeLockedSky>
{
public:
    void traverse(vsg::RecordTraversal& visitor) const override
    {
        auto* state = visitor.getState();
        if(!state)
        {
            vsg::Group::traverse(visitor);
            return;
        }
        vsg::dmat4 locked = state->modelviewMatrixStack.top();
        locked[3][0] = 0.0;
        locked[3][1] = 0.0;
        locked[3][2] = 0.0;
        state->modelviewMatrixStack.push(locked);
        vsg::Group::traverse(visitor);
        state->modelviewMatrixStack.pop();
    }
    using vsg::Group::traverse;
};
}

void SkyRenderer::Setup(vsg::Switch& colorOnly, VkExtent2D extent)
{
    m_skyRoot = EyeLockedSky::create();
    m_skyTransform = vsg::MatrixTransform::create();
    m_deepSkyDraw = vsg::Switch::create();
    m_deepSkyDraw->addChild(true, m_skyTransform);
    m_skyRoot->addChild(m_deepSkyDraw);
    m_planetRoot = vsg::Group::create();
    m_deepPlanetDraw = vsg::Switch::create();
    m_planetRoot->addChild(m_deepPlanetDraw);
    colorOnly.addChild(kColorOnlyMask, m_skyRoot);
    colorOnly.addChild(kColorOnlyMask, m_planetRoot);
    auto skyLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, -1.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto skyPerspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 0.05, 2.0);
    m_skyCamera = vsg::Camera::create(skyPerspective, skyLookAt, vsg::ViewportState::create(extent));
}

void SkyRenderer::ApplyProjection(double aspect, int width, int height)
{
    if(m_skyCamera)
    {
        m_skyCamera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 0.05, 2.0);
        if(m_skyCamera->viewportState)
        {
            m_skyCamera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        }
    }
}

void SkyRenderer::UpdateBillboards(const vsg::LookAt* lookAt)
{
    for(auto& sized : m_planetStars)
    {
        if(sized.transform) m_view.UpdateBillboard(sized, lookAt);
    }
}

void SkyRenderer::CollectStarLabels(std::vector<ScreenLabel>& labels, double mjd) const
{
    if(m_appliedSkyVisible && m_appliedSkyNames && m_view.camera && m_deepSkyVisibility > 0.05f)
    {
        if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
        {
            const auto rotation = SkyRotationMatrix(mjd, m_backgroundMatrix);
            const auto& hips = m_starCatalog.HipPositions();
            for(const auto& starName : m_starCatalog.Names())
            {
                auto found = hips.find(starName.hip);
                if(found == hips.end() || starName.name.empty())
                {
                    continue;
                }
                const auto dir = RotateJ2000(found->second, rotation);
                labels.push_back({lookAt->eye + vsg::normalize(dir) * 1.0e7, starName.name,
                                  SceneColor(0.85f, 0.9f, 1.0f, 1.0f), 14});
            }
        }
    }
}

void SkyRenderer::CacheDeepSkyColors(vsg::Node& node, bool planets)
{
    auto& colors = planets ? m_deepPlanetColors : m_deepSkyColors;
    struct CollectColors : vsg::Visitor
    {
        std::vector<DeepSkyColors>& colors;
        explicit CollectColors(std::vector<DeepSkyColors>& values) : colors(values) {}
        void Collect(vsg::BufferInfoList& arrays, uint32_t firstBinding)
        {
            if(firstBinding > 3 || arrays.size() <= 3 - firstBinding) return;
            auto& info = arrays[3 - firstBinding];
            if(!info || !info->data) return;
            const auto* array = info->data->cast<vsg::vec4Array>();
            const auto* value = info->data->cast<vsg::vec4Value>();
            if(!array && !value) return;
            auto copy = vsg::vec4Array::create(array ? array->size() : 1);
            copy->properties = info->data->properties;
            if(array) std::copy(array->begin(), array->end(), copy->begin());
            else (*copy)[0] = value->value();
            copy->properties.dataVariance = vsg::DYNAMIC_DATA;
            colors.push_back({copy, std::vector<vsg::vec4>(copy->begin(), copy->end())});
            // Builder may share a constant colour array between unrelated nodes.
            // This branch owns its fading data and never alters a shared source.
            info = vsg::BufferInfo::create(copy);
        }
        void apply(vsg::Node& child) override { child.traverse(*this); }
        void apply(vsg::VertexIndexDraw& draw) override { Collect(draw.arrays, draw.firstBinding); }
        void apply(vsg::VertexDraw& draw) override { Collect(draw.arrays, draw.firstBinding); }
        void apply(vsg::Geometry& draw) override { Collect(draw.arrays, draw.firstBinding); }
        void apply(vsg::BindVertexBuffers& bind) override { Collect(bind.arrays, bind.firstBinding); }
    } collect(colors);
    node.accept(collect);
}

void SkyRenderer::UpdateDeepSkyVisibility(bool atmosphericEarth, const vsg::dvec3& sunDirection)
{
    float visibility = 1.0f;
    double height = 0.0, solarElevation = 0.0;
    if(atmosphericEarth && m_view.type == MAP_3D && m_view.camera)
    {
        const auto inverse = m_view.camera->viewMatrix->inverse();
        const vsg::dvec3 eye(inverse[3][0], inverse[3][1], inverse[3][2]);
        double longitude = 0.0, latitude = 0.0;
        GeoMath::EcefToGeodetic(eye, longitude, latitude, height);
        constexpr double radians = VMapConstants::DegToRad;
        const vsg::dvec3 up(std::cos(latitude * radians) * std::cos(longitude * radians),
            std::cos(latitude * radians) * std::sin(longitude * radians), std::sin(latitude * radians));
        solarElevation = std::asin(std::clamp(vsg::dot(up, sunDirection), -1.0, 1.0)) / radians;
        const auto smooth = [](double lower, double upper, double value)
        {
            const double t = std::clamp((value - lower) / (upper - lower), 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        };
        const double night = 1.0 - smooth(-18.0, -6.0, solarElevation);
        const double space = smooth(20000.0, 100000.0, height);
        visibility = static_cast<float>(night + (1.0 - night) * space);
    }
    m_deepSkyVisibility = visibility;
    const auto fade = [visibility](vsg::Switch* draw, std::vector<DeepSkyColors>& colors, float& applied)
    {
        if(!draw) return;
        draw->setAllChildren(visibility > 0.0f);
        if(applied == visibility) return;
        for(auto& entry : colors)
        {
            for(size_t i = 0; i < entry.original.size(); ++i)
            {
                const auto& original = entry.original[i];
                (*entry.data)[i].set(original.r * visibility, original.g * visibility,
                    original.b * visibility, original.a);
            }
            entry.data->dirty();
        }
        applied = visibility;
    };
    fade(m_deepSkyDraw, m_deepSkyColors, m_appliedSkyFade);
    fade(m_deepPlanetDraw, m_deepPlanetColors, m_appliedPlanetFade);
    if(m_view.diagnostics)
    {
        std::fprintf(stderr, "Sky visibility: height %.12g sun %.12g weight %.12g\n",
            height, solarElevation, visibility);
    }
}

bool SkyRenderer::Match(const CSpaceBackGroundImpl* background, bool skyVisible, const CSpaceEnvImpl::SkySnapshot& sky, ModelLoader& resources)
{
    if(!background) { m_skyImages.Clear(); m_planetImages.Clear(); }
    m_skyImagesDirty = m_skyImages.Poll(resources);
    m_planetImagesDirty = m_planetImages.Poll(resources);
    if(background) m_backgroundMatrix = background->BackgroundMatrix();
    // Planets follow the space background even when the map itself is hidden.
    MatchSky(skyVisible ? background : nullptr, sky.mjd);
    return MatchPlanets(background != nullptr, sky);
}

void SkyRenderer::MatchSky(const CSpaceBackGroundImpl* background, double mjd)
{
    if(!m_skyRoot || !m_skyTransform) return;
    m_skyTransform->matrix = vsg::dmat4(1.0);

    auto hasTransform = [&]()
    {
        for(const auto& child : m_skyRoot->children)
        {
            if(child == m_deepSkyDraw)
            {
                return true;
            }
        }
        return false;
    };

    if(!background)
    {
        if(hasTransform())
        {
            auto& children = m_skyRoot->children;
            children.erase(std::remove(children.begin(), children.end(), m_deepSkyDraw), children.end());
            m_compileNeeded = true;
        }
        m_appliedSkyVisible = false;
        return;
    }

    if(!hasTransform())
    {
        m_skyRoot->addChild(m_deepSkyDraw);
    }

    if(!m_starCatalog.Loaded())
    {
        m_starCatalog.Load(GetDataPath() + "Space/stars");
    }

    const int maxMag = background->MaxVisibleMagnitude();
    const bool milkyway = background->MilkywayVisible();
    const bool constellation = background->ConstellationLinesVisible();
    const bool starNames = background->StarNamesVisible() || background->ConstellationNamesVisible();
    const bool boundaries = background->BoundariesVisible();
    const bool rebuild = m_skyImagesDirty || !m_appliedSkyVisible
        || m_appliedSkyMagnitude != maxMag
        || m_appliedSkyMilkyway != milkyway
        || m_appliedSkyConstellation != constellation
        || m_appliedSkyNames != starNames
        || m_appliedSkyBoundaries != boundaries
        || std::abs(m_appliedSkyMjd - mjd) > 1.0 / 1440.0
        || m_appliedSkyHeight != m_view.height
        || m_skyTransform->children.empty();
    if(rebuild)
    {
        RebuildSky(maxMag, milkyway, constellation, starNames, boundaries, mjd);
        m_appliedSkyMagnitude = maxMag;
        m_appliedSkyMilkyway = milkyway;
        m_appliedSkyConstellation = constellation;
        m_appliedSkyNames = starNames;
        m_appliedSkyBoundaries = boundaries;
        m_appliedSkyMjd = mjd;
        m_appliedSkyHeight = m_view.height;
        m_compileNeeded = true;
    }
    m_appliedSkyVisible = true;
}

void SkyRenderer::RebuildSky(int maxMagnitude, bool milkyway, bool constellationLines, bool starNames, bool boundaries, double mjd)
{
    if(!m_skyTransform)
    {
        return;
    }
    m_skyImages.Clear();
    m_skyTransform->children.clear();
    m_deepSkyColors.clear();
    m_appliedSkyFade = -1.0f;
    if(!m_starCatalog.Loaded())
    {
        return;
    }

    const auto rotation = SkyRotationMatrix(mjd, m_backgroundMatrix);
    constexpr double kSkyRadius = 4.0e8;
    const double pixelAngle = 2.0 * VMapConstants::TanHalfFov / static_cast<double>(std::max(1, m_view.height));
    if(milkyway)
    {
        if(auto node = CreateMilkywaySphere(kSkyRadius * 0.995, rotation, m_skyImages.Read("Space/pixmaps/milkyway.png")))
        {
            m_skyTransform->addChild(node);
        }
    }

    std::vector<vsg::dvec3> dirs;
    std::vector<vsg::vec4> colors;
    std::vector<float> sizes;
    dirs.reserve(m_starCatalog.Stars().size());
    for(const auto& star : m_starCatalog.Stars())
    {
        if(star.mag > static_cast<float>(maxMagnitude))
        {
            continue;
        }
        dirs.push_back(RotateJ2000(star.j2000, rotation));
        const float brightness = std::clamp((static_cast<float>(maxMagnitude) + 1.5f - star.mag) / (static_cast<float>(maxMagnitude) + 2.5f), 0.08f, 0.55f);
        colors.push_back(vsg::vec4(star.color.r * brightness, star.color.g * brightness, star.color.b * brightness, 1.0f));
        const float halfPixels = 0.40f + 0.75f * brightness;
        sizes.push_back(static_cast<float>(static_cast<double>(halfPixels) * pixelAngle));
    }
    if(auto stars = CreateStarQuads(dirs, colors, sizes, kSkyRadius * 0.98))
    {
        m_skyTransform->addChild(stars);
    }

    if(constellationLines)
    {
        std::vector<std::pair<vsg::dvec3, vsg::dvec3>> segments;
        const auto& hips = m_starCatalog.HipPositions();
        for(const auto& line : m_starCatalog.Constellations())
        {
            auto a = hips.find(line.hip0);
            auto b = hips.find(line.hip1);
            if(a == hips.end() || b == hips.end())
            {
                continue;
            }
            segments.emplace_back(RotateJ2000(a->second, rotation), RotateJ2000(b->second, rotation));
        }
        const double lineHalfWidth = kSkyRadius * pixelAngle * 0.53;
        if(auto lines = CreateSkyLines(segments, kSkyRadius * 0.985, lineHalfWidth))
        {
            m_skyTransform->addChild(lines);
        }
    }

    if(boundaries)
    {
        std::vector<std::pair<vsg::dvec3, vsg::dvec3>> segments;
        for(const auto& strip : m_starCatalog.Boundaries())
        {
            for(std::size_t i = 1; i < strip.j2000.size(); ++i)
            {
                segments.emplace_back(RotateJ2000(strip.j2000[i - 1], rotation), RotateJ2000(strip.j2000[i], rotation));
            }
        }
        const double lineHalfWidth = kSkyRadius * pixelAngle * 0.30;
        if(auto lines = CreateSkyLines(segments, kSkyRadius * 0.982, lineHalfWidth, vsg::vec4(0.22f, 0.07f, 0.07f, 1.0f)))
        {
            m_skyTransform->addChild(lines);
        }
    }
    (void)starNames;
    ApplyDepthWriteOff(m_skyTransform);
    CacheDeepSkyColors(*m_skyTransform, false);
}

bool SkyRenderer::MatchPlanets(bool visible, const CSpaceEnvImpl::SkySnapshot& sky)
{
    if(!m_planetRoot) return false;
    if(!visible)
    {
        if(!m_planetRoot->children.empty())
        {
            m_planetRoot->children.clear();
            m_deepPlanetDraw->children.clear();
            m_deepPlanetColors.clear();
            m_appliedPlanetFade = -1.0f;
            m_planetStars.clear();
            m_appliedPlanetLod = -1;
            m_compileNeeded = true;
        }
        return false;
    }
    const double mjd = sky.mjd;
    const auto& positions = sky.planets;
    if(positions.size() < 11)
    {
        return false;
    }
    const auto rotation = SkyRotationMatrix(mjd, m_backgroundMatrix);

    struct PlanetDraw
    {
        int index;
        const char* texture;
        double equator;
        double polar;
        SceneColor color;
    };
    const PlanetDraw planets[] = {
        {0, "Space/pixmaps/mercury.png", 2439700.0, 2439700.0, SceneColor(0.90f, 0.80f, 0.80f, 1.0f)},
        {1, "Space/pixmaps/venus.png", 6051800.0, 6051800.0, SceneColor(1.00f, 1.00f, 0.80f, 1.0f)},
        {3, "Space/pixmaps/mars.png", 3396200.0, 3376200.0, SceneColor(1.00f, 0.84f, 0.68f, 1.0f)},
        {4, "Space/pixmaps/jupiter.png", 71492000.0, 66854000.0, SceneColor(0.80f, 0.90f, 1.00f, 1.0f)},
        {5, "Space/pixmaps/saturn.png", 60268000.0, 54364000.0, SceneColor(1.00f, 1.00f, 0.85f, 1.0f)},
        {6, "Space/pixmaps/uranus.png", 25559000.0, 24973000.0, SceneColor(0.75f, 0.95f, 1.00f, 1.0f)},
        {7, "Space/pixmaps/neptune.png", 24764000.0, 24341000.0, SceneColor(0.75f, 0.75f, 1.00f, 1.0f)},
        {8, "Space/pixmaps/pluto.png", 1195000.0, 1195000.0, SceneColor(1.00f, 1.00f, 1.00f, 1.0f)},
        {9, "Space/pixmaps/moon.png", 1738200.0, 1737400.0, SceneColor(1.00f, 1.00f, 1.00f, 1.0f)}
    };

    vsg::dvec3 eye;
    if(m_view.camera)
    {
        if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
        {
            eye = lookAt->eye;
        }
    }
    constexpr double kTanHalfFov = VMapConstants::TanHalfFov;
    const double viewportHeight = static_cast<double>(std::max(1, m_view.height));
    int lodMask = 0;
    constexpr double kDisplayCap = 8.0e8;
    struct PlanetView
    {
        vsg::dvec3 position;
        double scale{0.0};
        double pixels{0.0};
    };
    PlanetView views[9];
    for(int i = 0; i < 9; ++i)
    {
        const auto& planet = planets[i];
        const auto& j2000 = positions[static_cast<std::size_t>(planet.index)];
        vsg::dvec3 pos = TransformJ2000(vsg::dvec3(j2000.GetX(), j2000.GetY(), j2000.GetZ()), rotation);
        const double distance = vsg::length(pos);
        if(distance < 1.0)
        {
            continue;
        }
        const double display = std::min(distance, kDisplayCap);
        const double scale = display / distance;
        pos = vsg::normalize(pos) * display;
        const double range = std::max(1.0, vsg::length(pos - eye));
        const double pixels = planet.equator * scale / range * viewportHeight / kTanHalfFov;
        views[i] = {pos, scale, pixels};
        if(pixels >= 20.0)
        {
            lodMask |= (1 << i);
        }
        if(pixels >= 4.0)
        {
            // Resolved small disks retain their physical angular size without a large texture.
            lodMask |= (1 << (i + 9));
        }
    }
    if(!m_planetImagesDirty && std::abs(m_appliedPlanetMjd - mjd) < 1.0 / 1440.0 && lodMask == m_appliedPlanetLod && !m_planetRoot->children.empty())
    {
        return false;
    }

    m_planetImages.Clear();
    m_planetRoot->children.clear();
    m_deepPlanetDraw->children.clear();
    m_deepPlanetColors.clear();
    m_appliedPlanetFade = -1.0f;
    m_planetRoot->addChild(m_deepPlanetDraw);
    m_planetStars.clear();
    vsg::ref_ptr<vsg::Builder> starBuilder;
    vsg::StateInfo starState;
    for(int i = 0; i < 9; ++i)
    {
        const auto& planet = planets[i];
        const auto& view = views[i];
        if(view.scale == 0.0)
        {
            continue;
        }
        const bool useTexture = (lodMask & (1 << i)) != 0;
        const bool useBody = (lodMask & (1 << (i + 9))) != 0;
        if(useBody)
        {
            auto texture = useTexture ? CreateRgbaTexture(m_planetImages.Read(planet.texture)) : vsg::ref_ptr<vsg::Data>();
            if(auto body = CreateTexturedEllipsoid(planet.equator * view.scale, planet.polar * view.scale, texture, planet.color))
            {
                auto transform = vsg::MatrixTransform::create(vsg::translate(view.position));
                transform->addChild(body);
                if(planet.index == 9) m_planetRoot->addChild(transform);
                else m_deepPlanetDraw->addChild(true, transform);
            }
        }
        else
        {
            if(!starBuilder)
            {
                QImage picture = m_planetImages.Read("Space/pixmaps/star.png").convertToFormat(QImage::Format_RGBA8888);
                for(int y = 0; y < picture.height(); ++y)
                {
                    auto* line = picture.scanLine(y);
                    for(int x = 0; x < picture.width(); ++x)
                    {
                        // Some star images have an opaque black border; do not emit a rectangle.
                        const int intensity = std::max({line[x * 4], line[x * 4 + 1], line[x * 4 + 2]});
                        line[x * 4 + 3] = static_cast<uchar>(line[x * 4 + 3] * intensity / 255);
                    }
                }
                starBuilder = CreatePbrBuilder();
                starBuilder->shaderSet = SkyShaderSet();
                starState.lighting = false;
                starState.blending = true;
                starState.two_sided = true;
                starState.image = CreateRgbaTexture(picture);
            }
            if(!starState.image)
            {
                continue;
            }
            vsg::GeometryInfo quad;
            quad.dx = vsg::vec3(2.0f, 0.0f, 0.0f);
            quad.dy = vsg::vec3(0.0f, 2.0f, 0.0f);
            quad.color = ToColor(planet.color);
            if(auto geom = starBuilder->createQuad(quad, starState))
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = view.position;
                sized.pixels = std::clamp(view.pixels * 0.5, 1.0, 1.5);
                const double radius = sized.pixels * m_view.MetersPerPixel(sized.ecef);
                sized.transform->matrix = vsg::translate(sized.ecef) * vsg::scale(radius, radius, radius);
                sized.transform->addChild(geom);
                if(planet.index == 9) m_planetRoot->addChild(sized.transform);
                else m_deepPlanetDraw->addChild(true, sized.transform);
                m_planetStars.push_back(sized);
            }
        }
    }

    ApplyDepthWriteOff(m_planetRoot);
    CacheDeepSkyColors(*m_deepPlanetDraw, true);
    m_appliedPlanetMjd = mjd;
    m_appliedPlanetLod = lodMask;
    m_compileNeeded = true;
    return true;
}

void SkyRenderer::SyncSkyCamera()
{
    if(!m_skyCamera || !m_view.camera)
    {
        return;
    }
    auto mainLook = m_view.camera->viewMatrix.cast<vsg::LookAt>();
    auto skyLook = m_skyCamera->viewMatrix.cast<vsg::LookAt>();
    if(!mainLook || !skyLook)
    {
        return;
    }
    vsg::dvec3 dir = mainLook->center - mainLook->eye;
    if(vsg::length(dir) < 1e-9)
    {
        dir = vsg::dvec3(0.0, -1.0, 0.0);
    }
    else
    {
        dir = vsg::normalize(dir);
    }
    skyLook->eye = vsg::dvec3(0.0, 0.0, 0.0);
    skyLook->center = dir;
    skyLook->up = mainLook->up;

    if(auto skyPersp = m_skyCamera->projectionMatrix.cast<vsg::Perspective>())
    {
        if(auto mainPersp = m_view.camera->projectionMatrix.cast<vsg::Perspective>())
        {
            skyPersp->fieldOfViewY = mainPersp->fieldOfViewY;
            skyPersp->aspectRatio = mainPersp->aspectRatio;
        }
        else if(m_view.height > 0)
        {
            skyPersp->aspectRatio = static_cast<double>(std::max(1, m_view.width)) / static_cast<double>(m_view.height);
        }
    }
    if(m_skyCamera->viewportState && m_view.camera->viewportState)
    {
        const auto& vp = m_view.camera->viewportState->getViewport();
        m_skyCamera->viewportState->set(static_cast<int32_t>(vp.x), static_cast<int32_t>(vp.y),
                                        static_cast<uint32_t>(vp.width), static_cast<uint32_t>(vp.height));
    }
}
