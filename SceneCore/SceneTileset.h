#pragma once

#include <vsgCs/TilesetNode.h>

// vsgCs 1.1 shutdown() posts continuations that reference its nodes by raw
// pointer. The owning scene retires the native objects and awaits their native
// destruction events directly, including worlds replaced between two frames.
class SceneTileset : public vsg::Inherit<vsgCs::TilesetNode, SceneTileset>
{
public:
    using Inherit::Inherit;
    std::weak_ptr<void> Lifetime() const { return lifetime; }

private:
    friend class SceneRuntime;
    std::shared_ptr<void> lifetime = std::make_shared<int>(0);
};
