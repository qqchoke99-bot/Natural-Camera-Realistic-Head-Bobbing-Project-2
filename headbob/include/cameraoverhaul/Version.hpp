#pragma once

#include <cstdint>
#include <string_view>

#if !defined(HEADBOB_TARGET_BUILD)
#error "HEADBOB_TARGET_BUILD must be defined; build with the xmake option mcver"
#endif

namespace cameraoverhaul {

// The package version is completed by scripts/package_levipack.py, which
// appends the Minecraft build this .levipack was compiled for, e.g.
// "2.4.0" -> "2.4.0-1.26.70".
inline constexpr std::string_view Name = "RealisticHeadBob";
inline constexpr std::string_view Author = "port";
inline constexpr std::string_view Description = "Realistic step head-bob + cinematic camera (CameraOverhaul base) for Minecraft Bedrock.";
inline constexpr std::string_view Version = "2.4.0";
inline constexpr std::uint32_t SdkVersion = 1;
inline constexpr std::string_view RuntimeLibrary = "libRealisticHeadBob.so";

// Game build this binary was pinned to (for the menu description).
#if HEADBOB_TARGET_BUILD >= 12670
inline constexpr std::string_view TargetGameVersion = "1.26.70";
#elif HEADBOB_TARGET_BUILD >= 12662
inline constexpr std::string_view TargetGameVersion = "1.26.62";
#else
#error "unsupported HEADBOB_TARGET_BUILD"
#endif

}
