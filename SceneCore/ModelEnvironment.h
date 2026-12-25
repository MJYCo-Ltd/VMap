#ifndef VMAP_MODELENVIRONMENT_H
#define VMAP_MODELENVIRONMENT_H

#include <SceneGraph/SceneType.h>
#include <vsg/all.h>

// Immutable baked textures are shared; each renderer owns its camera/light UBO.
class ModelEnvironment
{
public:
    bool Bind(vsg::Node& instance, vsg::Device* device);
    void Update(const vsg::dmat4& inverseView, const vsg::dvec3& up,
                const vsg::dvec3& sun, const SceneColor& night, bool map2d, bool fillEnabled, float reflectionWeight);
    bool Active() const { return m_bound; }

private:
    bool Ensure(vsg::Device* device);

    vsg::ref_ptr<vsg::DescriptorSet> m_environment;
    vsg::ref_ptr<vsg::vec4Array> m_parameters;
    bool m_attempted{false};
    bool m_bound{false};
};

#endif
