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

    const auto tree = SnapshotHud(hud, width, height);
    const auto addNode = [&](const auto& self, const HudNodeSnapshot& state) -> void
    {
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(state.node))
            m_appliedHudChildren[plot] = state.revision;
        if(!state.visible) return;
        switch(state.kind)
        {
        case HudNodeSnapshot::Text:
            addText(m_hudRoot, state.box, state.text, state.fontSize, state.color);
            break;
        case HudNodeSnapshot::Button:
            addQuad(m_hudRoot, state.box, SceneColor(0.12f, 0.16f, 0.22f, 0.82f));
            addText(m_hudRoot, state.box, state.text, state.fontSize, state.color);
            break;
        case HudNodeSnapshot::Image:
            addImage(m_hudRoot, state.box, state.image);
            break;
        case HudNodeSnapshot::Layout:
            addQuad(m_hudRoot, state.box, state.color);
            for(const auto& child : state.children) self(self, child);
            break;
        default: break;
        }
    };
    for(const auto& state : tree) addNode(addNode, state);
    m_compileNeeded = true;
}

bool HudRenderer::ProjectEcefToHud(const vsg::dvec3& ecef, float& hudX, float& hudY) const
{
    if(!m_labelCameraValid)
    {
        return false;
    }
    const double width = std::max(1, m_labelWidth);
    const double height = std::max(1, m_labelHeight);
    const auto clip = m_labelClip * vsg::dvec4(ecef.x, ecef.y, ecef.z, 1.0);
    if(clip.w <= 1.0e-6)
    {
        return false;
    }
    const auto ndc = clip / clip.w;
    if(ndc.x < -1.2 || ndc.x > 1.2 || ndc.y < -1.2 || ndc.y > 1.2)
    {
        return false;
    }
    if(m_labelLookAt)
    {
        const auto& eye = m_labelEye;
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

void HudRenderer::InvalidateLabelHosts(const std::unordered_set<const void*>& changes)
{
    for(const auto* source : changes)
    {
        if(m_labelHosts.contains(source))
        {
            m_labelCandidatesReady = false;
            break;
        }
    }
    const auto lifetimeRevision = IOsgSceneNode::LifetimeRevision();
    if(m_labelHostLifetimeRevision == lifetimeRevision) return;
    m_labelHostLifetimeRevision = lifetimeRevision;
    // Weak identities are inspected only on retirement, never on static frames.
    // Retirements in another scene do not invalidate this renderer's candidates.
    if(std::any_of(m_labelHosts.begin(), m_labelHosts.end(), [](const auto& dependency)
        { return dependency.second.expired(); })) m_labelCandidatesReady = false;
}

void HudRenderer::CollectScreenLabels(ISceneNode* node, std::vector<ScreenLabel>& labels)
{
    if(!node || !SceneTree::RenderMatchIndex::Contains(node, SceneTree::MatchKind::Labels) || !node->IsVisible())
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
            // Attachment ownership is distinct from render-tree reachability.
            // Map-point positions are authored on their private drawing node.
            auto* host = label->AttachNode();
            const auto remember = [this](CPlotNodeBase* source)
            {
                if(source) m_labelHosts[source] = source->GetLifetime();
            };
            remember(dynamic_cast<CPlotNodeBase*>(host));
            if(auto* point = dynamic_cast<CMapPointImpl*>(host)) remember(point->DrawPoint());
            labels.push_back({ToEcef(label->DrawPos(host)), label->Text(), label->FontFillColor(),
                              static_cast<int>(std::max(12.0f, label->FontSize()))});
        }
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        const auto& state = m_view.SatelliteState(satellite);
        if(state.hasPosition && !state.name.empty())
        {
            const auto& pos = state.position;
            labels.push_back({vsg::dvec3(pos.x, pos.y, pos.z), state.name, state.fontFill,
                              std::max(12, state.fontSize)});
        }
    }
    for(auto* child : SceneTree::RenderMatchIndex::Children(node, SceneTree::MatchKind::Labels)) CollectScreenLabels(child, labels);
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
    const auto revision = SceneTree::RenderMatchIndex::Revision(SceneTree::MatchKind::Labels);
    const bool candidatesRebuilt = !m_labelCandidatesReady || m_labelCandidatesRevision != revision ||
        (!root && !m_labelCandidates.empty());
    if(candidatesRebuilt)
    {
        m_labelCandidates.clear();
        m_labelHosts.clear();
        CollectScreenLabels(root, m_labelCandidates);
        m_labelCandidatesRevision = revision;
        m_labelCandidatesReady = true;
    }
    std::vector<ScreenLabel> starLabels;
    sky.CollectStarLabels(starLabels, mjd);
    const bool cameraValid = m_view.camera && m_view.camera->projectionMatrix && m_view.camera->viewMatrix;
    const auto view = cameraValid ? m_view.camera->viewMatrix->transform() : vsg::dmat4();
    const auto projection = cameraValid ? m_view.camera->projectionMatrix->transform() : vsg::dmat4();
    const auto lookAt = cameraValid ? m_view.camera->viewMatrix.cast<vsg::LookAt>() : vsg::ref_ptr<vsg::LookAt>();
    const auto eye = lookAt ? lookAt->eye : vsg::dvec3();
    const auto candidateCount = m_labelCandidates.size();
    const bool candidateCountEqual = candidateCount == m_appliedLabelCandidateCount;
    const bool countsEqual = candidateCountEqual &&
        candidateCount + starLabels.size() == m_appliedScreenLabels.size();
    bool businessLabelsChanged = !candidateCountEqual || !m_labelProjectionApplied;
    bool labelsChanged = !countsEqual || !m_labelProjectionApplied;
    bool bindingsChanged = labelsChanged || m_labelTextDirty || !m_labelProjectionApplied;
    const auto compare = [&](const ScreenLabel& a, const ScreenLabel& b)
    {
        const bool appearanceChanged = a.text != b.text || a.fontSize != b.fontSize ||
            a.color.fR != b.color.fR || a.color.fG != b.color.fG ||
            a.color.fB != b.color.fB || a.color.fA != b.color.fA;
        const bool changed = appearanceChanged || a.ecef != b.ecef;
        labelsChanged |= changed;
        bindingsChanged |= appearanceChanged;
        return changed;
    };
    // The business candidate revision is authoritative. Static frames only
    // inspect the time/camera-dependent star subset, not every scene label.
    if(candidateCountEqual && (candidatesRebuilt || m_appliedLabelCandidatesRevision != m_labelCandidatesRevision))
    {
        for(std::size_t i = 0; i < candidateCount; ++i)
            businessLabelsChanged |= compare(m_labelCandidates[i], m_appliedScreenLabels[i]);
    }
    if(countsEqual)
    {
        for(std::size_t i = 0; i < starLabels.size(); ++i)
            compare(starLabels[i], m_appliedScreenLabels[candidateCount + i]);
    }
    if(labelsChanged)
    {
        if(businessLabelsChanged)
            m_appliedScreenLabels.assign(m_labelCandidates.begin(), m_labelCandidates.end());
        else
            m_appliedScreenLabels.resize(candidateCount);
        m_appliedScreenLabels.insert(m_appliedScreenLabels.end(), starLabels.begin(), starLabels.end());
    }
    m_appliedLabelCandidateCount = candidateCount;
    m_appliedLabelCandidatesRevision = m_labelCandidatesRevision;
    const auto& labels = m_appliedScreenLabels;
    const bool project = !m_labelProjectionApplied || labelsChanged ||
        cameraValid != m_labelCameraValid || view != m_labelView || projection != m_labelProjection ||
        static_cast<bool>(lookAt) != m_labelLookAt || eye != m_labelEye ||
        m_view.width != m_labelWidth || m_view.height != m_labelHeight;
    if(!project && !m_labelTextDirty)
    {
        return;
    }
    if(project)
    {
        m_labelView = view;
        m_labelProjection = projection;
        m_labelClip = projection * view;
        m_labelEye = eye;
        m_labelCameraValid = cameraValid;
        m_labelLookAt = static_cast<bool>(lookAt);
        m_labelWidth = m_view.width;
        m_labelHeight = m_view.height;
        m_labelProjectionApplied = true;
        m_labelPlacements.resize(labels.size());
        for(std::size_t i = 0; i < labels.size(); ++i)
        {
            auto& placement = m_labelPlacements[i];
            const bool wasVisible = placement.visible;
            placement.visible = ProjectEcefToHud(labels[i].ecef, placement.x, placement.y);
            bindingsChanged |= wasVisible != placement.visible;
            if(placement.visible && placement.transform)
            {
                placement.transform->matrix = vsg::translate(static_cast<double>(placement.x),
                    static_cast<double>(placement.y + 8.0f), 0.2);
            }
        }
    }
    m_labelTextDirty = false;
    if(!bindingsChanged) return;
    m_textCache->Release(TextCache::Labels);
    m_labelRoot->children.clear();
    for(std::size_t i = 0; i < labels.size(); ++i)
    {
        const auto& label = labels[i];
        auto& placement = m_labelPlacements[i];
        // Offscreen instances retain no texture references; TextCache can evict
        // their idle quads under the same bounded budget as rasterized text.
        if(placement.transform) placement.transform->children.clear();
        if(!placement.visible) continue;
        if(!placement.transform) placement.transform = vsg::MatrixTransform::create();
        placement.transform->matrix = vsg::translate(static_cast<double>(placement.x),
            static_cast<double>(placement.y + 8.0f), 0.2);
        const auto color = label.color.fA > 0.01f ? label.color : SceneColor(1.0f, 1.0f, 1.0f, 1.0f);
        // Only new GPU geometry needs compilation. Matrix placement, hiding,
        // reordering, and reattaching an already compiled quad do not.
        m_compileNeeded |= m_textCache->Add(placement.transform, label.text, label.fontSize,
            color, 0.18f, 0.0f, 0.0f, 0.0f, TextCache::Labels);
        if(!placement.transform->children.empty()) m_labelRoot->addChild(placement.transform);
    }
}
