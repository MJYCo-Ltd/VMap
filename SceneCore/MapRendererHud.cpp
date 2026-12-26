#include "MapRendererInternal.h"
#include "SceneTraversal.h"
#include "RenderData.h"
#include "MapRendererText.h"

using namespace MapRendererDetail;

HudRenderer::HudRenderer(const RenderViewport& viewport, bool& compileNeeded)
    : m_view(viewport), m_compileNeeded(compileNeeded), m_textCache(std::make_unique<TextCache>())
{
}

HudRenderer::~HudRenderer() = default;

void HudRenderer::Setup(VkExtent2D extent)
{
    m_hudRoot = vsg::Group::create();
    m_labelRoot = vsg::Group::create();
    m_hudRoot->addChild(m_labelRoot);
    auto hudLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 1.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 1.0, 0.0));
    auto hudOrtho = vsg::Orthographic::create(0.0, static_cast<double>(extent.width), 0.0, static_cast<double>(extent.height), 0.1, 10.0);
    m_hudCamera = vsg::Camera::create(hudOrtho, hudLookAt, vsg::ViewportState::create(extent));
}

void HudRenderer::ApplyHudProjection(int width, int height)
{
    if(!m_hudCamera)
    {
        return;
    }
    width = std::max(1, width);
    height = std::max(1, height);
    m_hudCamera->projectionMatrix = vsg::Orthographic::create(0.0, static_cast<double>(width), 0.0, static_cast<double>(height), 0.1, 10.0);
    if(m_hudCamera->viewportState)
    {
        m_hudCamera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
}

void HudRenderer::Match(CViewHud* hud, ModelLoader& resources)
{
    if(!hud) m_images.Clear();
    m_hudTextDirty |= m_images.Poll(resources);
    const int textReady = m_textCache->Poll();
    m_hudTextDirty |= (textReady & TextCache::Hud) != 0;
    m_labelTextDirty |= (textReady & TextCache::Labels) != 0;
    MatchHud(hud);
    m_textCache->Trim();
}

void HudRenderer::MatchHud(CViewHud* hud)
{
    if(!m_hudRoot) return;
    const int hudWidth = m_view.width;
    const int hudHeight = m_view.height;
    ApplyHudProjection(hudWidth, hudHeight);
    if(!hud)
    {
        m_textCache->Release(TextCache::Hud);
        const auto removed = std::erase_if(m_hudRoot->children, [this](const auto& child) { return child != m_labelRoot; });
        if(removed != 0)
        {
            m_compileNeeded = true;
        }
        m_appliedHudChildren.clear();
        m_appliedHudRevision = 0;
        return;
    }
    const auto revision = hud->Revision();
    if(!m_hudTextDirty && revision == m_appliedHudRevision && hudWidth == m_appliedHudWidth && hudHeight == m_appliedHudHeight)
    {
        if(!hud->IsVisible()) return;
        const auto changed = [this](const auto& self, IHudNode* child) -> bool
        {
            if(auto* plot = dynamic_cast<CPlotNodeBase*>(child))
            {
                const auto applied = m_appliedHudChildren.find(plot);
                if(applied == m_appliedHudChildren.end() || applied->second != plot->Revision()) return true;
            }
            if(!child || !child->IsVisible()) return false;
            if(auto* layout = dynamic_cast<CHudLayoutImpl*>(child))
            {
                for(auto* nested : layout->Children())
                {
                    if(self(self, nested)) return true;
                }
            }
            return false;
        };
        const auto children = hud->Children();
        if(std::none_of(children.begin(), children.end(), [&](auto* node) { return changed(changed, node); })) return;
    }
    RebuildHud(hud, hudWidth, hudHeight);
    m_hudTextDirty = false;
    m_appliedHudRevision = revision;
    m_appliedHudWidth = hudWidth;
    m_appliedHudHeight = hudHeight;
}

void HudRenderer::RebuildHud(CViewHud* hud, int width, int height)
{
    m_images.Clear();
    m_appliedHudChildren.clear();
    m_hudRoot->children.clear();
    m_textCache->Release(TextCache::Hud);
    if(m_labelRoot)
    {
        m_hudRoot->addChild(m_labelRoot);
    }
    if(!hud->IsVisible())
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

    auto addImage = [this](vsg::Group* parent, const HudScreenBox& box, const std::string& path)
    {
        if(!parent || path.empty())
        {
            return;
        }
        const auto image = m_images.Read(path);
        if(image.isNull())
        {
            return;
        }
        auto data = ConvertRgbaImage(image, VK_FORMAT_R8G8B8A8_UNORM, true);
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
        if(!node) return;
        // Hidden nodes still participate in revision matching so showing them
        // invalidates the layout, without rebuilding while they stay hidden.
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(node))
        {
            m_appliedHudChildren[plot] = plot->Revision();
        }
        if(!node->IsVisible()) return;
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

bool HudRenderer::ProjectEcefToHud(const vsg::dvec3& ecef, float& hudX, float& hudY) const
{
    if(!m_view.camera || !m_view.camera->projectionMatrix || !m_view.camera->viewMatrix)
    {
        return false;
    }
    const double width = std::max(1, m_view.width);
    const double height = std::max(1, m_view.height);
    const auto clip = m_view.camera->projectionMatrix->transform() * m_view.camera->viewMatrix->transform() *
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
    if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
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

void HudRenderer::CollectScreenLabels(ISceneNode* node, std::vector<ScreenLabel>& labels) const
{
    if(!node || !node->IsVisible())
    {
        return;
    }
    struct ScreenLabelsVisit;
    SceneTree::Visit<ScreenLabelsVisit> visit(node);
    if(!visit) return;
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
    }
    for(auto* child : SceneTree::ChildrenView(node)) CollectScreenLabels(child, labels);
}

void HudRenderer::MatchScreenLabels(ISceneNode* root, const SkyRenderer& sky, double mjd)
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
    if(!root) return;
    std::vector<ScreenLabel> labels;
    CollectScreenLabels(root, labels);
    sky.CollectStarLabels(labels, mjd);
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
