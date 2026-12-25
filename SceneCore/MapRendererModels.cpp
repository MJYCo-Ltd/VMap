#include "MapRendererInternal.h"

namespace MapRendererDetail
{
bool UnsupportedModelExtension(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == "ive" || suffix == "flt";
}

QString FindOsgConv()
{
    const QStringList candidates{
        QString::fromStdString(GetExePath()) + "osgconv.exe",
        QString::fromStdString(GetExePath()) + "tools/osgconv.exe",
        "E:/Code/Git/MJY/NewGL3/bin/osgconv.exe"
    };
    for(const auto& candidate : candidates)
    {
        if(QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return {};
}

bool ConvertModelWithOsgConv(const QString& source, const QString& dest)
{
    const QString tool = FindOsgConv();
    if(tool.isEmpty() || !QFileInfo::exists(source))
    {
        return false;
    }
    QDir().mkpath(QFileInfo(dest).absolutePath());
    QProcess process;
    process.start(tool, {source, dest});
    return process.waitForFinished(30000) && process.exitCode() == 0 && QFileInfo::exists(dest);
}

vsg::dmat4 SatelliteLocalToWorld(const vsg::dvec3& ecef)
{
    auto nadir = -vsg::normalize(ecef);
    if(vsg::length(nadir) < 1.0e-6)
    {
        nadir = vsg::dvec3(0.0, 0.0, -1.0);
    }
    auto xAxis = vsg::cross(vsg::dvec3(0.0, 0.0, 1.0), nadir);
    if(vsg::length(xAxis) < 1.0e-6)
    {
        xAxis = vsg::dvec3(1.0, 0.0, 0.0);
    }
    else
    {
        xAxis = vsg::normalize(xAxis);
    }
    const auto yAxis = vsg::normalize(vsg::cross(nadir, xAxis));
    const vsg::dmat4 rotation(
        xAxis.x, xAxis.y, xAxis.z, 0.0,
        yAxis.x, yAxis.y, yAxis.z, 0.0,
        nadir.x, nadir.y, nadir.z, 0.0,
        0.0, 0.0, 0.0, 1.0);
    return vsg::translate(ecef) * rotation;
}

vsg::ref_ptr<vsg::Node> LoadReadableModel(const std::string& path)
{
    if(path.empty())
    {
        return {};
    }
    QString requested = QString::fromStdString(path);
    if(QFileInfo(requested).isRelative() && !QFileInfo::exists(requested) &&
        QFileInfo::exists(QString::fromStdString(GetDataPath()) + requested))
    {
        requested = QString::fromStdString(GetDataPath()) + requested;
    }
    const QFileInfo info(requested);
    const std::string key = info.absoluteFilePath().toStdString();
    static std::mutex cacheMutex;
    static std::unordered_map<std::string, vsg::ref_ptr<vsg::Node>> cache;
    std::lock_guard<std::mutex> lock(cacheMutex);
    if(auto found = cache.find(key); found != cache.end()) return ModelSupport::Instantiate(found->second);
    auto options = SceneOptions(info.absolutePath());
    vsg::ref_ptr<vsg::Node> loaded;
    QString loadedPath = info.absoluteFilePath();
    if(!UnsupportedModelExtension(info.filePath()))
    {
        loaded = vsg::read_cast<vsg::Node>(loadedPath.toStdString(), options);
    }
    if(!loaded)
    {
        const QString stem = info.absolutePath() + "/" + info.completeBaseName();
        QStringList converted{stem + ".vsgt", stem + ".vsgb", stem + ".gltf", stem + ".glb", stem + ".obj"};
        const QString cacheObj = QString::fromStdString(GetExePath()) + "Cache/models/" + info.completeBaseName() + ".obj";
        if(UnsupportedModelExtension(info.filePath()) || info.suffix().toLower() == "osg" ||
           info.suffix().toLower() == "osgb" || info.suffix().toLower() == "osgt")
        {
            if(!QDir(info.absolutePath()).entryList({"*.rgb"}, QDir::Files).isEmpty())
            {
                converted.removeAll(stem + ".obj");
                converted.prepend(stem + ".obj");
            }
            if(QFileInfo::exists(cacheObj)) converted.prepend(cacheObj);
        }
        for(const auto& candidate : converted)
        {
            if(!QFileInfo::exists(candidate) || UnsupportedModelExtension(candidate))
            {
                continue;
            }
            loaded = vsg::read_cast<vsg::Node>(candidate.toStdString(), options);
            if(loaded)
            {
                loadedPath = candidate;
                break;
            }
        }
        if(!loaded && (UnsupportedModelExtension(info.filePath()) || info.suffix().toLower() == "osg" ||
            info.suffix().toLower() == "osgb" || info.suffix().toLower() == "osgt") &&
            !QFileInfo::exists(cacheObj) && ConvertModelWithOsgConv(info.absoluteFilePath(), cacheObj))
        {
            loaded = vsg::read_cast<vsg::Node>(cacheObj.toStdString(), options);
            loadedPath = cacheObj;
        }
        if(!loaded)
        {
            qWarning() << "VMap cannot read model" << info.filePath();
        }
    }
    if(loaded)
    {
        ModelSupport::LogMaterials(*loaded, info.absoluteFilePath(), loadedPath);
    }
    if(!loaded) return {};
    cache[key] = loaded;
    return ModelSupport::Instantiate(loaded);
}
}

using namespace MapRendererDetail;

void MapRenderer::RebuildPlot(CPlotNodeBase* node)
{
    auto* group = node ? dynamic_cast<vsg::Group*>(node->GetRealNode()) : nullptr;
    if(!group)
    {
        return;
    }
    group->children.clear();
    m_screenSized.erase(node);

    if(auto* point = dynamic_cast<CPointImpl*>(node))
    {
        if(point->GetCount() > 0)
        {
            vsg::ref_ptr<vsg::Node> geom;
            if(auto texture = CreateRgbaTexture(LoadPicture(point->Image())))
            {
                geom = CreatePbrTexturedQuad(vsg::dvec3(-1.0, -1.0, 0.0), vsg::dvec3(2.0, 0.0, 0.0), vsg::dvec3(0.0, 2.0, 0.0), texture, point->DrawColor(), true);
            }
            if(!geom)
            {
                geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, point->DrawColor());
            }
            if(geom)
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = ToEcef(point->Position());
                sized.pixels = std::max(2.0, 0.5 * static_cast<double>(point->DrawSize()));
                const double radius = sized.pixels * MetersPerPixel(sized.ecef);
                sized.transform->matrix = vsg::translate(sized.ecef) * vsg::scale(radius, radius, radius);
                sized.transform->addChild(geom);
                group->addChild(sized.transform);
                m_screenSized[node] = sized;
            }
        }
        return;
    }
    if(auto* line = dynamic_cast<CLineImpl*>(node))
    {
        const float width = static_cast<float>(std::max(1u, line->GetLineWidth()) * m_linePixelMeters);
        if(auto geom = CreateRibbon(line->GetMulPos(), width, line->DrawColor()))
        {
            group->addChild(geom);
        }
        return;
    }
    if(auto* polygon = dynamic_cast<CPolygonImpl*>(node))
    {
        if(polygon->IsFill())
        {
            if(auto geom = CreateFill(polygon->GetMulPos(), polygon->DrawColor()))
            {
                group->addChild(geom);
            }
        }
        if(polygon->IsShowOutLine() || !polygon->IsFill())
        {
            auto outline = polygon->GetMulPos();
            if(outline.size() >= 2)
            {
                outline.push_back(outline.front());
                if(auto geom = CreateRibbon(outline, static_cast<float>(1.5 * m_linePixelMeters), polygon->DrawColor()))
                {
                    group->addChild(geom);
                }
            }
        }
        return;
    }
    if(dynamic_cast<CLabelImpl*>(node))
    {
        return;
    }
    if(auto* image = dynamic_cast<CImageImpl*>(node))
    {
        QImage picture = image->Image();
        if(picture.isNull())
        {
            picture = LoadPicture(image->Path());
        }
        if(auto texture = CreateRgbaTexture(picture))
        {
            const auto size = image->DrawSize();
            const float width = size.unWidth > 0 ? static_cast<float>(size.unWidth) * 2000.0f : 180000.0f;
            const float height = size.unHeight > 0 ? static_cast<float>(size.unHeight) * 2000.0f : 180000.0f;
            if(auto quad = CreatePbrTexturedQuad(vsg::dvec3(-width * 0.5, -height * 0.5, 0.0),
                                                vsg::dvec3(width, 0.0, 0.0),
                                                vsg::dvec3(0.0, height, 0.0),
                                                texture,
                                                image->Color()))
            {
                group->addChild(quad);
            }
        }
        return;
    }
    if(auto* cover = dynamic_cast<CMapCoverImageImpl*>(node))
    {
        ScenePos left = cover->LeftUp();
        ScenePos right = cover->RightDown();
        const auto info = cover->Cover();
        if((left.dX == 0.0 && left.dY == 0.0 && right.dX == 0.0 && right.dY == 0.0) && !info.vPosInfo.empty())
        {
            left.dX = right.dX = info.vPosInfo.front().dX;
            left.dY = right.dY = info.vPosInfo.front().dY;
            for(const auto& sample : info.vPosInfo)
            {
                left.dX = std::min(left.dX, sample.dX);
                left.dY = std::max(left.dY, sample.dY);
                right.dX = std::max(right.dX, sample.dX);
                right.dY = std::min(right.dY, sample.dY);
            }
        }
        if(auto mesh = CreateCoverMesh(info, cover->MinColor(), cover->MaxColor()))
        {
            group->addChild(mesh);
            return;
        }
        ScenePos rightUp = right; rightUp.dX = right.dX; rightUp.dY = left.dY; rightUp.dZ = left.dZ;
        ScenePos leftDown = left; leftDown.dX = left.dX; leftDown.dY = right.dY; leftDown.dZ = right.dZ;
        const auto origin = ToEcef(left);
        const auto dx = ToEcef(rightUp) - origin;
        const auto dy = ToEcef(leftDown) - origin;
        if(auto texture = CreateRgbaTexture(LoadPicture(cover->BoundImage())))
        {
            if(auto geom = CreatePbrTexturedQuad(origin, dx, dy, texture, cover->MaxColor()))
            {
                group->addChild(geom);
            }
        }
        else
        {
            std::vector<ScenePos> quad{left, rightUp, right, leftDown};
            if(auto geom = CreateFill(quad, cover->MaxColor()))
            {
                group->addChild(geom);
            }
        }
        return;
    }
    if(auto* polygon3d = dynamic_cast<CPolygon3DImpl*>(node))
    {
        const auto points = polygon3d->GetMulPos();
        if(points.size() >= 3)
        {
            if(auto geom = CreateFill(points, polygon3d->DrawColor()))
            {
                group->addChild(geom);
            }
            std::vector<ScenePos> top = points;
            for(auto& point : top)
            {
                point.dZ += polygon3d->Height();
            }
            if(auto geom = CreateFill(top, polygon3d->DrawColor()))
            {
                group->addChild(geom);
            }
            for(size_t i = 0; i < points.size(); ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                ScenePos aTop = a; aTop.dZ += polygon3d->Height();
                ScenePos bTop = b; bTop.dZ += polygon3d->Height();
                std::vector<ScenePos> wall{a, b, bTop, aTop};
                if(auto geom = CreateFill(wall, polygon3d->DrawColor()))
                {
                    group->addChild(geom);
                }
            }
        }
        return;
    }
    if(auto* model = dynamic_cast<CSceneModelImpl*>(node))
    {
        if(auto loaded = LoadReadableModel(model->Path()))
        {
            BindModelEnvironment(*loaded);
            group->addChild(loaded);
        }
        return;
    }
    if(auto* sensor = dynamic_cast<CSensorImpl*>(node))
    {
        const float distance = static_cast<float>(std::max(1.0, sensor->DrawDistance()));
        const SceneColor color = sensor->DrawColor();
        constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
        auto* cone = dynamic_cast<CConeSensorImpl*>(node);
        if(cone || dynamic_cast<CBeamSensorImpl*>(node) || dynamic_cast<CRadarSensorImpl*>(node))
        {
            const double angle = std::clamp(cone ? cone->Angle() : 5.0, 0.01, 89.0);
            const float radius = static_cast<float>(distance * std::tan(angle * kDeg2Rad));
            std::vector<vsg::vec3> base;
            for(int i = 0; i < 120; ++i)
            {
                const float a = static_cast<float>(i) * 3.14159265f / 60.0f;
                base.emplace_back(radius * std::cos(a), radius * std::sin(a), distance);
            }
            if(auto geom = CreateSensorFrustum(base, color))
            {
                group->addChild(geom);
            }
        }
        else if(auto* scone = dynamic_cast<CSConeSensorImpl*>(node))
        {
            const float h = static_cast<float>(distance * std::tan(std::clamp(scone->HAngle(), 0.01, 89.0) * kDeg2Rad));
            const float v = static_cast<float>(distance * std::tan(std::clamp(scone->VAngle(), 0.01, 89.0) * kDeg2Rad));
            const std::vector<vsg::vec3> base{{-h, -v, distance}, {h, -v, distance}, {h, v, distance}, {-h, v, distance}};
            if(auto geom = CreateSensorFrustum(base, color))
            {
                group->addChild(geom);
            }
        }
        else if(auto* box = dynamic_cast<CBoxSensorImpl*>(node))
        {
            auto builder = CreatePbrBuilder();
            vsg::StateInfo state;
            InitPbrState(state);
            state.blending = color.fA < 0.999f;
            vsg::GeometryInfo geom;
            geom.dx.set(distance * 2.0f, 0.0f, 0.0f);
            geom.dy.set(0.0f, static_cast<float>(distance * 2.0 * box->YXRadio()), 0.0f);
            geom.dz.set(0.0f, 0.0f, static_cast<float>(distance * 2.0 * box->ZXRadio()));
            geom.color = ToColor(color);
            if(auto shape = builder->createBox(geom, state))
            {
                ApplyPbrMaterial(shape, color, 0.12f, 0.40f, true);
                group->addChild(shape);
            }
        }
        else
        {
            if(auto* ellipsoid = dynamic_cast<CEllipsoidSensorImpl*>(node))
            {
                const double equator = std::max(1.0, ellipsoid->Equator());
                const double polar = std::max(1.0, ellipsoid->Polar() > 0.0 ? ellipsoid->Polar() : equator);
                if(auto geom = CreateTexturedEllipsoid(equator, polar, CreateRgbaTexture(LoadPicture(ellipsoid->Image())), color))
                {
                    group->addChild(geom);
                }
            }
            else if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), distance, color))
            {
                group->addChild(geom);
            }
        }
        return;
    }
    if(auto* mapPoint = dynamic_cast<CMapPointImpl*>(node))
    {
        AttachChild(group, mapPoint->DrawPoint());
        return;
    }
    if(auto* mapLine = dynamic_cast<CMapLineImpl*>(node))
    {
        AttachChild(group, mapLine->DrawLine());
        return;
    }
    if(auto* mapPolygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        AttachChild(group, mapPolygon->DrawPolygon());
        return;
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        AttachChild(group, mapPolygon3d->DrawPolygon());
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        const auto geo = location->GeoPos();
        const auto ecef = ToEcef(geo);
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = GeoMath::LocalToWorldMatrix(geo.dX, geo.dY, ecef);
        AttachChild(transform, location->SceneNode());
        group->addChild(transform);
        return;
    }
    auto addOrbitAndMarker = [&](const std::vector<SatelliteEcefPoint>& orbit, const SceneColor& color, int width, bool hasPos, const SatelliteEcefPoint& pos, const std::string& name, const std::string& modelPath, double scale)
    {
        std::vector<vsg::dvec3> points;
        points.reserve(orbit.size());
        for(const auto& point : orbit)
        {
            points.emplace_back(point.x, point.y, point.z);
        }
        const float ribbon = static_cast<float>(std::max(1, width) * m_linePixelMeters);
        if(auto geom = CreateEcefRibbon(points, ribbon, color))
        {
            group->addChild(geom);
        }
        if(!hasPos)
        {
            return;
        }
        const vsg::dvec3 ecef(pos.x, pos.y, pos.z);
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = SatelliteLocalToWorld(ecef);
        if(!modelPath.empty())
        {
            std::string resolved = modelPath;
            if(QFileInfo(QString::fromStdString(resolved)).isRelative())
            {
                resolved = GetDataPath() + modelPath;
            }
            if(auto model = LoadReadableModel(resolved))
            {
                BindModelEnvironment(*model);
                const double modelScale = std::max(1.0e-6, scale);
                auto modelTransform = vsg::MatrixTransform::create();
                modelTransform->matrix = vsg::scale(modelScale, modelScale, modelScale);
                modelTransform->addChild(model);
                transform->addChild(modelTransform);
            }
        }
        if(transform->children.empty())
        {
            if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, color))
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = ecef;
                sized.pixels = 6.0;
                const double radius = sized.pixels * MetersPerPixel(ecef);
                sized.transform->matrix = vsg::translate(ecef) * vsg::scale(radius, radius, radius);
                sized.transform->addChild(geom);
                group->addChild(sized.transform);
                m_screenSized[node] = sized;
            }
        }
        transform->addChild(vsg::Group::create());
        group->addChild(transform);
        (void)name;
    };
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        addOrbitAndMarker(satellite->OrbitPoints(), satellite->OrbitColor(), satellite->OrbitWidth(),
                          satellite->HasPosition(), satellite->CurrentPosition(), satellite->Name(),
                          satellite->ModelPath(), satellite->Scale());
        return;
    }
    if(auto* orbit = dynamic_cast<COribitImpl*>(node))
    {
        addOrbitAndMarker(orbit->OrbitPoints(), orbit->OrbitColor(), 3, false, {}, {}, {}, 1.0);
    }
}
