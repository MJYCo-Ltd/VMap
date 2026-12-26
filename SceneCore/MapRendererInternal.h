#ifndef VMAP_MAPRENDERER_INTERNAL_H
#define VMAP_MAPRENDERER_INTERNAL_H

// Shared declarations for the internal renderer translation units.
#include "MapRenderer.h"
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include "MapImpl.h"
#include "SceneGroupImpl.h"
#include "PlotNodes.h"
#include "HudNodes.h"
#include "SpaceEnv.h"
#include "SatelliteNodes.h"
#include "ExtraNodes.h"
#include "SceneGroups.h"
#include "GeoMath.h"
#include "NodeAbilityStore.h"
#include "TerrainHeight.h"
#include "EarthSurface.h"
#include "ModelSupport.h"
#include "ModelIbl.h"
#include "ModelEnvironment.h"
#include "VisualDepth.h"
#include "FlatAbility.h"
#include <ISceneCore.h>
#include <Inner/IOsgSceneNode.h>
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <SceneGraph/ISceneNode.h>
#include <Math/VecMat.h>
#include <Satellite/CoorSys.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QFontMetricsF>
#include <QStringList>
#include <QIODevice>
#include <QPainter>
#include <QPainterPath>
#include <QTextStream>
#include <QDateTime>
#include <QStandardPaths>

#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <vsgCs/RuntimeEnvironment.h>
#include <vsgCs/TilesetNode.h>
#include <vsgCs/CsTileMapServiceRasterOverlay.h>
#include <vsgCs/jsonUtils.h>
#include <CesiumGeospatial/Ellipsoid.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <vector>

namespace MapRendererDetail
{
// VSG's native shadow View uses mask 1. Normal rendering retains MASK_ALL.
inline constexpr vsg::Mask kSunShadowMask = 0x1;
inline constexpr vsg::Mask kColorOnlyMask = ~kSunShadowMask;
using MapModelState::kModelLoaded;
using MapModelState::kModelReflections;
using MapModelState::kModelFlags;

uint32_t SceneModelFlags(vsg::Node& root);

vsg::ref_ptr<vsg::ShaderSet> SkyShaderSet();
vsg::ref_ptr<vsg::Options> SceneOptions(const QString& modelDirectory = {});
vsg::ref_ptr<vsg::StateGroup> CreateSkyStateGroup();
vsg::ref_ptr<vsg::Builder> CreatePbrBuilder();
void InitPbrState(vsg::StateInfo& state);
vsg::ref_ptr<vsg::StateGroup> CreatePbrStateGroup(vsg::Builder* builder, vsg::StateInfo state);
vsg::ref_ptr<vsg::PbrMaterialValue> MakePbrMaterial(const SceneColor& color, float metallic, float roughness, bool emissive);

void ApplyPbrMaterial(vsg::Node* node, const SceneColor& color, float metallic, float roughness, bool emissive);

void ApplyPlotTint(vsg::Node* node, const SceneColor& color, float metallic, float roughness, bool emissive, bool& compileNeeded);

vsg::ref_ptr<vsg::Node> CreateTexturedEllipsoid(double equator, double polar, vsg::ref_ptr<vsg::Data> texture, const SceneColor& color);
vsg::ref_ptr<vsg::Node> CreateCoverMesh(const CoverInfo& info, const SceneColor& minColor, const SceneColor& maxColor);
vsg::dvec3 ToEcef(const ScenePos& pos);
vsg::vec4 ToColor(const SceneColor& color);
vsg::ref_ptr<vsg::Node> CreateColorSphere(const vsg::dvec3& center, float radius, const SceneColor& color);
vsg::ref_ptr<vsg::Node> CreateEcefRibbon(const std::vector<vsg::dvec3>& points, float width, const SceneColor& color);
vsg::ref_ptr<vsg::Node> CreateRibbon(const std::vector<ScenePos>& points, float width, const SceneColor& color);
vsg::ref_ptr<vsg::Data> CreateRgbaTexture(const QImage& picture);
vsg::ref_ptr<vsg::Node> CreatePbrTexturedQuad(const vsg::dvec3& origin,
                                             const vsg::dvec3& dx,
                                             const vsg::dvec3& dy,
                                             vsg::ref_ptr<vsg::Data> texture,
                                             const SceneColor& tint,
                                             bool emissive = false);
vsg::ref_ptr<vsg::Node> CreateFill(const std::vector<ScenePos>& points, const SceneColor& color);
vsg::ref_ptr<vsg::Node> CreateSensorFrustum(const std::vector<vsg::vec3>& base, const SceneColor& color);
void SyncGroup(RenderNodeRegistry& nodes, bool& compileNeeded, vsg::Group* parent, std::span<ISceneNode* const> children, vsg::Node* keepFirst);

void AttachChild(RenderNodeRegistry& nodes, vsg::Group* parent, ISceneNode* child);

void ApplyDepthWriteOff(vsg::Node* node);

vsg::dvec3 RotateJ2000(const vsg::dvec3& j2000, const Math::CMatrix& matrix);

vsg::dmat4 ToVsgMatrix(const Math::CMatrix& matrix);

}

#endif
