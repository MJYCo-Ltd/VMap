#include "MapRendererInternal.h"
#include "MapRendererText.h"

using namespace MapRendererDetail;

void MapRenderer::MatchHud()
{
    if(!m_hudRoot || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    auto* view = m_scene->mainQtWindow()->mainView();
    const auto snapshot = view->Snapshot();
    int hudWidth = snapshot.width;
    int hudHeight = snapshot.height;
    if(m_window)
    {
        const auto extent = m_window->extent2D();
        if(extent.width > 0 && extent.height > 0)
        {
            hudWidth = static_cast<int>(extent.width);
            hudHeight = static_cast<int>(extent.height);
        }
    }
    ApplyHudProjection(hudWidth, hudHeight);
    auto* hud = view->hudImpl();
    if(!hud)
    {
        m_textCache->Release(TextCache::Hud);
        const auto removed = std::erase_if(m_hudRoot->children, [this](const auto& child) { return child != m_labelRoot; });
        if(removed != 0)
        {
            m_compileNeeded = true;
        }
        m_appliedHudRevision = 0;
        return;
    }
    hud->Init();
    const auto revision = hud->Revision();
    if(!m_hudTextDirty && revision == m_appliedHudRevision && hudWidth == m_appliedHudWidth && hudHeight == m_appliedHudHeight)
    {
        bool childChanged = false;
        for(auto* child : hud->Children())
        {
            if(auto* plot = dynamic_cast<CPlotNodeBase*>(child))
            {
                plot->Init();
                const auto childRevision = plot->Revision();
                auto applied = m_appliedPlotRevision.find(plot);
                if(applied == m_appliedPlotRevision.end() || applied->second != childRevision)
                {
                    childChanged = true;
                    break;
                }
            }
            if(auto* layout = dynamic_cast<CHudLayoutImpl*>(child))
            {
                for(auto* nested : layout->Children())
                {
                    if(auto* plot = dynamic_cast<CPlotNodeBase*>(nested))
                    {
                        plot->Init();
                        const auto nestedRevision = plot->Revision();
                        auto applied = m_appliedPlotRevision.find(plot);
                        if(applied == m_appliedPlotRevision.end() || applied->second != nestedRevision)
                        {
                            childChanged = true;
                            break;
                        }
                    }
                }
            }
            if(childChanged)
            {
                break;
            }
        }
        if(!childChanged)
        {
            return;
        }
    }
    RebuildHud(hudWidth, hudHeight);
    m_hudTextDirty = false;
    m_appliedHudRevision = revision;
    m_appliedHudWidth = hudWidth;
    m_appliedHudHeight = hudHeight;
}

void MapRenderer::RebuildHud(int width, int height)
{
    if(!m_hudRoot || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    m_hudRoot->children.clear();
    m_textCache->Release(TextCache::Hud);
    if(m_labelRoot)
    {
        m_hudRoot->addChild(m_labelRoot);
    }
    auto* hud = m_scene->mainQtWindow()->mainView()->hudImpl();
    if(!hud || !hud->IsVisible())
    {
        m_compileNeeded = true;
        return;
    }
    auto addQuad = [](vsg::Group* parent, const HudScreenBox& box, const SceneColor& color)
    {
        if(!parent || box.w <= 0.0f || box.h <= 0.0f || color.fA <= 0.01f)
        {
            return;
        }
        auto builder = vsg::Builder::create();
        vsg::StateInfo state;
        state.lighting = false;
        state.blending = color.fA < 0.999f;
        state.two_sided = true;
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(box.x + box.w * 0.5f, box.y + box.h * 0.5f, 0.0f);
        geom.dx = vsg::vec3(box.w, 0.0f, 0.0f);
        geom.dy = vsg::vec3(0.0f, box.h, 0.0f);
        geom.color = ToColor(color);
        if(auto quad = builder->createQuad(geom, state))
        {
            parent->addChild(quad);
        }
    };

    auto addText = [this](vsg::Group* parent, const HudScreenBox& box, const std::string& text, int fontSize, const SceneColor& color)
    {
        m_textCache->Add(parent, text, fontSize, color, 0.15f, box.x + 4.0f, box.y + 4.0f, 0.1f, TextCache::Hud);
    };

    auto addImage = [](vsg::Group* parent, const HudScreenBox& box, const std::string& path)
    {
        if(!parent || path.empty())
        {
            return;
        }
        QString file = QString::fromStdString(path);
        if(!QFileInfo(file).isAbsolute())
        {
            file = QString::fromStdString(GetDataPath()) + file;
        }
        QImage image;
        if(!image.load(file))
        {
            return;
        }
        image = image.convertToFormat(QImage::Format_RGBA8888);
        auto data = vsg::ubvec4Array2D::create(static_cast<uint32_t>(image.width()), static_cast<uint32_t>(image.height()));
        data->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
        data->properties.dataVariance = vsg::STATIC_DATA;
        for(int y = 0; y < image.height(); ++y)
        {
            const auto* line = reinterpret_cast<const uchar*>(image.constScanLine(image.height() - 1 - y));
            for(int x = 0; x < image.width(); ++x)
            {
                (*data)(x, y) = vsg::ubvec4(line[x * 4], line[x * 4 + 1], line[x * 4 + 2], line[x * 4 + 3]);
            }
        }
        auto builder = vsg::Builder::create();
        vsg::StateInfo state;
        state.lighting = false;
        state.blending = true;
        state.two_sided = true;
        state.image = data;
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(box.x + box.w * 0.5f, box.y + box.h * 0.5f, 0.0f);
        geom.dx = vsg::vec3(box.w, 0.0f, 0.0f);
        geom.dy = vsg::vec3(0.0f, box.h, 0.0f);
        if(auto quad = builder->createQuad(geom, state))
        {
            parent->addChild(quad);
        }
    };

    std::function<void(IHudNode*, const HudScreenBox&)> addNode;
    addNode = [&](IHudNode* node, const HudScreenBox& box)
    {
        if(!node || !node->IsVisible())
        {
            return;
        }
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(node))
        {
            plot->Init();
            m_appliedPlotRevision[plot] = plot->Revision();
        }
        if(auto* text = dynamic_cast<CHudTextImpl*>(node))
        {
            addText(m_hudRoot, box, text->Text(), text->FontSize(), text->Color());
            return;
        }
        if(auto* button = dynamic_cast<CHudButtonImpl*>(node))
        {
            addQuad(m_hudRoot, box, SceneColor(0.12f, 0.16f, 0.22f, 0.82f));
            addText(m_hudRoot, box, button->Text(), button->FontSize(), button->Color());
            return;
        }
        if(auto* image = dynamic_cast<CHudImageImpl*>(node))
        {
            addImage(m_hudRoot, box, image->Image());
            return;
        }
        if(auto* layout = dynamic_cast<CHudLayoutImpl*>(node))
        {
            addQuad(m_hudRoot, box, layout->FillColor());
            std::vector<std::pair<IHudNode*, HudScreenBox>> children;
            LayoutHudChildren(layout, box, children);
            for(const auto& child : children)
            {
                addNode(child.first, child.second);
            }
        }
    };

    for(auto* child : hud->Children())
    {
        addNode(child, PlaceHudNode(child, width, height));
    }
    m_compileNeeded = true;
}

bool MapRenderer::ProjectEcefToHud(const vsg::dvec3& ecef, float& hudX, float& hudY) const
{
    if(!m_camera || !m_camera->projectionMatrix || !m_camera->viewMatrix || !m_window)
    {
        return false;
    }
    const auto extent = m_window->extent2D();
    const double width = std::max(1u, extent.width);
    const double height = std::max(1u, extent.height);
    const auto clip = m_camera->projectionMatrix->transform() * m_camera->viewMatrix->transform() *
                      vsg::dvec4(ecef.x, ecef.y, ecef.z, 1.0);
    if(clip.w <= 1.0e-6)
    {
        return false;
    }
    const auto ndc = clip / clip.w;
    if(ndc.x < -1.2 || ndc.x > 1.2 || ndc.y < -1.2 || ndc.y > 1.2)
    {
        return false;
    }
    if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
    {
        const auto eye = lookAt->eye;
        const auto hit = GeoMath::IntersectEllipsoid(eye, ecef - eye);
        if(hit && vsg::length(*hit - eye) + 2000.0 < vsg::length(ecef - eye))
        {
            return false;
        }
    }
    const float screenX = static_cast<float>((ndc.x * 0.5 + 0.5) * width);
    const float screenY = static_cast<float>((ndc.y * 0.5 + 0.5) * height);
    hudX = screenX;
    hudY = static_cast<float>(height) - screenY;
    return true;
}

void MapRenderer::CollectScreenLabels(ISceneNode* node, std::vector<ScreenLabel>& labels) const
{
    if(!node || !node->IsVisible())
    {
        return;
    }
    if(auto* label = dynamic_cast<CLabelImpl*>(node))
    {
        if(!label->Text().empty())
        {
            labels.push_back({ToEcef(label->DrawPos()), label->Text(), label->FontFillColor(),
                              static_cast<int>(std::max(12.0f, label->FontSize()))});
        }
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        if(satellite->HasPosition() && !satellite->Name().empty())
        {
            const auto pos = satellite->CurrentPosition();
            labels.push_back({vsg::dvec3(pos.x, pos.y, pos.z), satellite->Name(), satellite->FontFillColor(),
                              std::max(12, satellite->FontSize())});
        }
        for(auto* child : satellite->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        for(auto* child : group->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        for(auto* child : flash->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        for(auto* child : scale->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        for(auto* child : lod->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        for(auto* child : camera->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        for(auto* child : attitude->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        for(auto* child : screen->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        for(auto* child : visual->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        for(auto* child : env->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        CollectScreenLabels(location->SceneNode(), labels);
    }
}

void MapRenderer::MatchScreenLabels()
{
    if(!m_hudRoot || !m_labelRoot)
    {
        return;
    }
    const auto attached = std::find(m_hudRoot->children.begin(), m_hudRoot->children.end(), m_labelRoot) != m_hudRoot->children.end();
    if(!attached)
    {
        m_hudRoot->addChild(m_labelRoot);
        m_compileNeeded = true;
    }
    if(!m_scene || !m_scene->mapImpl())
    {
        return;
    }
    std::vector<ScreenLabel> labels;
    for(auto* child : m_scene->mapImpl()->Snapshot().children)
    {
        CollectScreenLabels(child, labels);
    }
    if(m_scene->userRoot())
    {
        CollectScreenLabels(m_scene->userRoot(), labels);
    }
    if(m_appliedSkyVisible && m_appliedSkyNames && m_camera)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            const double mjd = m_skySnapshot.mjd;
            Math::CMatrix rotation = Aerospace::CCoorSys::J20002ECF(mjd);
            if(auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv()))
            {
                if(auto* background = env->BackgroundImpl())
                {
                    const Math::CMatrix custom = background->BackgroundMatrix();
                    if(custom.Row() >= 3 && custom.Col() >= 3 && !custom.IsId())
                    {
                        rotation = custom;
                    }
                }
            }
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
    std::string signature;
    for(const auto& label : labels)
    {
        float hudX = 0.0f;
        float hudY = 0.0f;
        if(!ProjectEcefToHud(label.ecef, hudX, hudY))
        {
            continue;
        }
        const auto color = label.color.fA > 0.01f ? label.color : SceneColor(1.0f, 1.0f, 1.0f, 1.0f);
        const auto key = TextCache::Key(label.text, label.fontSize, color, 0.18f, true);
        const auto length = key.size();
        signature.append(reinterpret_cast<const char*>(&length), sizeof(length));
        signature += key;
        signature += "@" + std::to_string(static_cast<int>(hudX)) + "," +
                     std::to_string(static_cast<int>(hudY)) + ";";
    }
    if(!m_labelTextDirty && signature == m_labelSignature)
    {
        return;
    }
    m_labelSignature = signature;
    m_labelTextDirty = false;
    m_textCache->Release(TextCache::Labels);
    const bool hadLabels = !m_labelRoot->children.empty();
    m_labelRoot->children.clear();
    for(const auto& label : labels)
    {
        float hudX = 0.0f;
        float hudY = 0.0f;
        if(!ProjectEcefToHud(label.ecef, hudX, hudY))
        {
            continue;
        }
        const auto color = label.color.fA > 0.01f ? label.color : SceneColor(1.0f, 1.0f, 1.0f, 1.0f);
        m_textCache->Add(m_labelRoot, label.text, label.fontSize, color, 0.18f, hudX, hudY + 8.0f, 0.2f, TextCache::Labels);
    }
    if(hadLabels || !m_labelRoot->children.empty())
    {
        m_compileNeeded = true;
    }
}
