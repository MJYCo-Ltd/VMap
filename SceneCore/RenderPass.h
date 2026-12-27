#pragma once
#include <vsg/core/Mask.h>
#include <cstdint>

// Private renderer facts and pass masks, shared by recording, model matching
// and probe extraction. Loaded instances remain the resource authority.
namespace MapModelState
{
inline constexpr std::uint32_t kModelLoaded = 1;
inline constexpr std::uint32_t kModelReflections = 2;
inline constexpr const char* kModelFlags = "vmapSceneModelFlags";
inline constexpr const char* kProbeVisible = "vmapProbeVisible";
}
namespace MapRendererDetail
{
// VSG's native shadow View uses mask 1; main color recording retains MASK_ALL.
inline constexpr vsg::Mask kSunShadowMask = 0x1;
inline constexpr vsg::Mask kColorOnlyMask = ~kSunShadowMask;
}
