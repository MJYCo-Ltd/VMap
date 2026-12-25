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
    void RotateAboutEarthAxis(double radians);
    void FollowCenter(const vsg::dvec3& center);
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
    vsg::ref_ptr<vsgCs::WorldNode> m_world;
    bool m_map2d{false};
    bool m_locked{false};
};

#endif
