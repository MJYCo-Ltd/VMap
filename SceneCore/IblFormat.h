#pragma once

#include <cstdint>

namespace IblFormat
{
inline constexpr std::uint32_t DiffuseSize = 32;
inline constexpr std::uint32_t SpecularSize = 128;
inline constexpr std::uint32_t Levels = 8;
inline constexpr std::uint32_t BrdfSize = 128;
inline constexpr std::uint32_t Magic = 0x354C4249u;

// Little-endian header: Magic, DiffuseSize, SpecularSize, Levels, BrdfSize.
// Payload: day diffuse E/pi, day GGX specular mips, dusk diffuse E/pi,
// dusk GGX specular mips (RGBA16F), then split-sum BRDF (RG16F).
// Cubes are mip-major, +X,-X,+Y,-Y,+Z,-Z; rows follow Vulkan samplerCube.
// Environment frame: +Z zenith, +X solar horizontal projection, +Y = Z cross X.
}
