#ifndef VMAP_MAPCONTROL_H
#define VMAP_MAPCONTROL_H

#include <CsApp/MapManipulator.h>
#include <vsgCs/WorldNode.h>

class MapControl : public vsg::Inherit<vsgCs::MapManipulator, MapControl>
{
public:
    MapControl(const vsg::ref_ptr<vsgCs::WorldNode>& world, const vsg::ref_ptr<vsg::Camera>& camera);

    void ApplyViewPoint(const vsg::dvec3& center, double distance, double azimuthDeg, double elevDeg, bool map2d);
    void SetMode(bool map2d, bool locked);
    void SetTracking(bool tracking) { m_tracking = tracking; }
    void RotateAboutEarthAxis(double radians);
    void FollowCenter(const vsg::dvec3& center);
    void RefreshCamera();
    void SyncCameraCache(bool constrained, bool terrainAdjusted = false);
    vsgCs::WorldNode* World() const { return m_world.get(); }
    double Distance() const { return getDistance(); }

    using vsgCs::MapManipulator::apply;
    void apply(vsg::KeyPressEvent& event) override;
    void apply(vsg::ButtonPressEvent& event) override;
    void apply(vsg::ButtonReleaseEvent& event) override;
    void apply(vsg::MoveEvent& event) override;
    void apply(vsg::ScrollWheelEvent& event) override;
    void apply(vsg::FrameEvent& event) override;

private:
    void PrepareInteraction();
    vsg::ref_ptr<vsgCs::WorldNode> m_world;
    std::optional<vsg::dmat4> m_surfaceView;
    bool m_map2d{false};
    bool m_locked{false};
    bool m_tracking{false};
    bool m_poseDirty{false};
    bool m_scrollTask{false};
    bool m_scrollFrame{false};
};

#endif
