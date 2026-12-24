#ifndef VMAP_EXTRANODES_H
#define VMAP_EXTRANODES_H

#include "PlotNodes.h"
#include <Plot/Common/ISceneModel.h>
#include <Plot/Map/IMapCoverImage.h>
#include <Plot/Map/IMapPolygon3D.h>
#include <Plot/SceneShape/IBeamSensor.h>
#include <Plot/SceneShape/IBoxSensor.h>
#include <Plot/SceneShape/IConeSensor.h>
#include <Plot/SceneShape/IEllipsoidSensor.h>
#include <Plot/SceneShape/IImage.h>
#include <Plot/SceneShape/IPolygon3D.h>
#include <Plot/SceneShape/IRadarSensor.h>
#include <Plot/SceneShape/ISConeSensor.h>
#include <Plot/SceneShape/ISceneDonut.h>
#include <QImage>
#include <string>
#include <vector>

#define VMAP_NODE_STUBS \
    void AlwasOnTop(bool) override {} \
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; } \
    bool RemoveAbility(ABILITY_TYPE) override { return false; } \
    void AbilityChanged() override {} \
    void MergeStateSet(unsigned) override {} \
    void RemoveStateSet(unsigned) override {} \
    unsigned StateSet() override { return 0; } \
    void BindVisualOverlay(vsg::StateGroup*) override {} \
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

class CImageImpl : public IImage, public CPlotNodeBase
{
public:
    explicit CImageImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void SetQImage(const QImage& image) override;
    QImage Image() const;
    SceneImageSize DrawSize() const { return ImageSize(); }
    std::string Path() const { return ImagePath(); }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void ImageSizeChanged() override { Touch(); }
    void ImagePathChanged() override { Touch(); }
    void ImageDataChanged() override { Touch(); }
    QImage m_image;
};

class CMapCoverImageImpl : public IMapCoverImage, public CPlotNodeBase
{
public:
    explicit CMapCoverImageImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IMapSceneNode* AsMapSceneNode() override { return this; }
    void SetCoverInfo(const CoverInfo& info) override;
    void SetCeDian(const std::vector<CeDian>& points) override;
    void SetMinValueColor(const SceneColor& color) override;
    void SetMaxValueColor(const SceneColor& color) override;
    void SetBound(const ScenePos& leftUp, const ScenePos& rightDown, const std::string& image) override;
    CoverInfo Cover() const;
    std::vector<CeDian> Points() const;
    SceneColor MinColor() const;
    SceneColor MaxColor() const;
    ScenePos LeftUp() const;
    ScenePos RightDown() const;
    std::string BoundImage() const;
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
protected:
    void VisibleChanged() override { Touch(); }
    void TerrainTypeChanged() override { Touch(); }
    CoverInfo m_cover;
    std::vector<CeDian> m_points;
    SceneColor m_minColor{0.0f, 0.2f, 1.0f, 0.55f};
    SceneColor m_maxColor{1.0f, 0.2f, 0.1f, 0.55f};
    ScenePos m_leftUp;
    ScenePos m_rightDown;
    std::string m_boundImage;
};

class CPolygon3DImpl : public IPolygon3D, public CPlotNodeBase
{
public:
    explicit CPolygon3DImpl(ISceneGraph* scene);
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
    SceneColor DrawColor() const { return Color(); }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void HeightChanged() override { Touch(); }
    std::vector<ScenePos> m_points;
};

class CMapPolygon3DImpl : public IMapPolygon3D, public CPlotNodeBase
{
public:
    explicit CMapPolygon3DImpl(ISceneGraph* scene);
    ~CMapPolygon3DImpl() override;
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IMapSceneNode* AsMapSceneNode() override { return this; }
    CPolygon3DImpl* DrawPolygon() const { return m_polygon; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
protected:
    void VisibleChanged() override { Touch(); }
    void TerrainTypeChanged() override { Touch(); }
    CPolygon3DImpl* m_polygon{};
};

class CSceneModelImpl : public ISceneModel, public CPlotNodeBase
{
public:
    explicit CSceneModelImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    ISceneModel* AsSceneModel() override { return this; }
    void SetPath(const std::string& path) { m_path = path; Touch(); }
    std::string Path() const { return m_path; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
protected:
    void VisibleChanged() override { Touch(); }
    void InitAttitudeChanged() override { Touch(); }
    std::string m_path;
};

class CSensorImpl : public CPlotNodeBase
{
public:
    explicit CSensorImpl(ISceneGraph* scene);
    SceneColor DrawColor() const;
    double DrawDistance() const;
    ISensor* Sensor() const { return m_sensor; }
protected:
    ISensor* m_sensor{};
};

class CConeSensorImpl : public IConeSensor, public CSensorImpl
{
public:
    explicit CConeSensorImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
};

class CBoxSensorImpl : public IBoxSensor, public CSensorImpl
{
public:
    explicit CBoxSensorImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
};

class CSConeSensorImpl : public ISConeSensor, public CSensorImpl
{
public:
    explicit CSConeSensorImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
};

class CEllipsoidSensorImpl : public IEllipsoidSensor, public CSensorImpl
{
public:
    explicit CEllipsoidSensorImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
};

class CRadarSensorImpl : public IRadarSensor, public CSensorImpl
{
public:
    explicit CRadarSensorImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void SetRadarData(const std::string& path, bool relative) override;
    std::string RadarPath() const { return m_path; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
    std::string m_path;
};

class CBeamSensorImpl : public IBeamSensor, public CSensorImpl
{
public:
    explicit CBeamSensorImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
};

class CDonutImpl : public ISceneDonut, public CSensorImpl
{
public:
    explicit CDonutImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_NODE_STUBS
protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ColorChanged() override { Touch(); }
    void ShapeChanged() override { Touch(); }
    void DistanceChanged() override { Touch(); }
    void ShowTypeChanged() override { Touch(); }
    void EffectsChanged() override { Touch(); }
    void CountChanged() override { Touch(); }
    void DirectionChanged() override { Touch(); }
    void FreqChanged() override { Touch(); }
    void ShowBackChanged() override { Touch(); }
};

#endif
