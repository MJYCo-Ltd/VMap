#pragma once

#include <vsg/core/ref_ptr.h>

#include <memory>

namespace vsgCs { class TilesetNode; }
class TiandituTiles;

void AddTiandituOverlay(const vsg::ref_ptr<vsgCs::TilesetNode>& tileset,
                       const std::shared_ptr<TiandituTiles>& tiles, std::weak_ptr<void> lifetime);
