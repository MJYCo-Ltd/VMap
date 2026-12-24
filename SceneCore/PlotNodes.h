#ifndef VMAP_PLOTNODES_H
#define VMAP_PLOTNODES_H

#include <Plot/IPlot.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Map/IMapLine.h>
#include <Plot/Map/IMapPolygon.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/SceneShape/IPoint.h>
#include <Plot/SceneShape/ILine.h>
#include <Plot/SceneShape/IPolygon.h>
#include <Plot/SceneShape/ILabel.h>
#include <Inner/IOsgSceneNode.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class CPlotNodeBase : public IOsgSceneNode
{
public:
    explicit CPlotNodeBase(ISceneGraph* scene);
    ISceneGraph* Scene() const { return m_scene; }
    std::uint64_t Revision() const;
    void Touch();

protected:
    void InitNode() override;
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void RequestRender();

    ISceneGraph* m_scene{};
    mutable std::mutex m_plotMutex;
    std::uint64_t m_revision{1};
};

class CPointImpl : public IPoint, public CPlotNodeBase
{
public:
    explicit CPointImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void AddPoint(int index, const ScenePos& pos) override;
    void AddPoint(const ScenePos& pos) override;
    bool RemovePoint(int index) override;
    bool UpdatePoint(int index, const ScenePos& pos) override;
    void SetMultPos(const std::vector<ScenePos>& positions) override;
    std::vector<ScenePos> GetMulPos() const override;
    int GetCount() const override;
    ScenePos GetPoint(int index) const override;
    void Clear() override;
    void NeedUpdate() override;
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    ScenePos Position() const;
    SceneColor DrawColor() const { return Color(); }
    float DrawSize() const { return PointSize(); }

protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void PointSizeChanged() override { Touch(); }
    void ImagePathChanged() override { Touch(); }

    std::vector<ScenePos> m_points;
};

class CLineImpl : public ILine, public CPlotNodeBase
{
public:
    explicit CLineImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void AddPoint(int index, const ScenePos& pos) override;
    void AddPoint(const ScenePos& pos) override;
    bool RemovePoint(int index) override;
    bool UpdatePoint(int index, const ScenePos& pos) override;
    void SetMultPos(const std::vector<ScenePos>& positions) override;
    std::vector<ScenePos> GetMulPos() const override;
    int GetCount() const override;
    ScenePos GetPoint(int index) const override;
    void Clear() override;
    void NeedUpdate() override;
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    SceneColor DrawColor() const { return Color(); }

protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void LineWidthChanged() override { Touch(); }
    void LineTypeChanged() override { Touch(); }
    void GlowChanged() override { Touch(); }

    std::vector<ScenePos> m_points;
};

class CPolygonImpl : public IPolygon, public CPlotNodeBase
{
public:
    explicit CPolygonImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void AddPoint(int index, const ScenePos& pos) override;
    void AddPoint(const ScenePos& pos) override;
    bool RemovePoint(int index) override;
    bool UpdatePoint(int index, const ScenePos& pos) override;
    void SetMultPos(const std::vector<ScenePos>& positions) override;
    std::vector<ScenePos> GetMulPos() const override;
    int GetCount() const override;
    ScenePos GetPoint(int index) const override;
    void Clear() override;
    void NeedUpdate() override;
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    SceneColor DrawColor() const { return Color(); }

protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DrawChanged() override { Touch(); }

    std::vector<ScenePos> m_points;
};

class CLabelImpl : public ILabel, public CPlotNodeBase
{
public:
    explicit CLabelImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    bool SetAttachNode(ISceneNode*) override { return false; }
    bool DisAttachNode(ISceneNode*) override { return false; }
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void FontChanged() override { Touch(); }
    void InfoChanged() override { Touch(); }
    void PosChanged() override { Touch(); }
    void BoundingBoxVisibleChanged() override { Touch(); }
    void FontSizeChanged() override { Touch(); }
    void FillColorChanged() override { Touch(); }
    void OutColorChanged() override { Touch(); }
    void BoundingBoxColorChanged() override { Touch(); }
    void PixelOffChanged() override { Touch(); }
};

class CMapPointImpl : public IMapPoint, public CPlotNodeBase
{
public:
    explicit CMapPointImpl(ISceneGraph* scene);
    ~CMapPointImpl() override;
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IMapSceneNode* AsMapSceneNode() override { return this; }
    CPointImpl* DrawPoint() const { return m_point; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override { Touch(); }
    void TerrainTypeChanged() override { Touch(); }

    CPointImpl* m_point{};
};

class CMapLineImpl : public IMapLine, public CPlotNodeBase
{
public:
    explicit CMapLineImpl(ISceneGraph* scene);
    ~CMapLineImpl() override;
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IMapSceneNode* AsMapSceneNode() override { return this; }
    void Update() override { Touch(); }
    CLineImpl* DrawLine() const { return m_line; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override { Touch(); }
    void TerrainTypeChanged() override { Touch(); }

    CLineImpl* m_line{};
};

class CMapPolygonImpl : public IMapPolygon, public CPlotNodeBase
{
public:
    explicit CMapPolygonImpl(ISceneGraph* scene);
    ~CMapPolygonImpl() override;
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IMapSceneNode* AsMapSceneNode() override { return this; }
    CPolygonImpl* DrawPolygon() const { return m_polygon; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override { Touch(); }
    void TerrainTypeChanged() override { Touch(); }

    CPolygonImpl* m_polygon{};
};

class CMapLocationImpl : public IMapLocation, public CPlotNodeBase
{
public:
    explicit CMapLocationImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IMapSceneNode* AsMapSceneNode() override { return this; }
    void SetSceneNode(ISceneNode* node) override;
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override { Touch(); }
    void TerrainTypeChanged() override { Touch(); }
    void PosChanged() override { Touch(); }
};

class CPlot : public IPlot
{
public:
    explicit CPlot(ISceneGraph* scene);
    ~CPlot() override;
    void RegisterPlotType() override {}
    ISceneGroup* CreateSceneGroup(SCENE_GROUP_TYPE) override;
    ISceneNode* CreateSceneNode(const std::string& name) override;
    ISceneNode* LoadSceneNode(const std::string& path, bool relative) override;
    ISceneNode* FindNodeByID(unsigned int id) override;
    void FreeNoUseSceneNode() override {}

private:
    std::vector<ISceneNode*> m_nodes;
};

#endif
