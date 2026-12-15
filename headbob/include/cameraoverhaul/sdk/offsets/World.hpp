#pragma once

#include <cstddef>

// One package is compiled for exactly one game build (xmake option `mcver`,
// which sets HEADBOB_TARGET_BUILD); the offsets are compile-time constants so a
// package can never read the component table with another build's offsets.
#if !defined(HEADBOB_TARGET_BUILD)
#error "HEADBOB_TARGET_BUILD must be defined; build with the xmake option mcver"
#endif

namespace cameraoverhaul::sdk::offsets {

namespace Actor {
#if HEADBOB_TARGET_BUILD >= 12670
// 1.26.70 - the actor component table gained an entry and both offsets moved
// +0x8 vs 1.26.62 (checked against the 26_70 library):
//   state vector 0x230 - Vec3 getter @0xF56AC98:
//     ldr x8, [x0, #0x230]; ldp s0, s1, [x8]; ldr s2, [x8, #8]; ret
//   actor rotation 0x240 - single-field setters @0xF56BE78 (+0), then (+4),
//     (+8): current pitch/yaw then previous, so the Vec2 is at +0
inline constexpr std::size_t mStateVectorComponent = 0x230;
inline constexpr std::size_t mActorRotationComponent = 0x240;
#elif HEADBOB_TARGET_BUILD >= 12662
// 1.26.62 - verified in game; both moved +0x20 vs the v2 tree's 0x208/0x218
// (Vec3 getter @0xFD8ED18, rotation field setters @0xFD8FD90).
inline constexpr std::size_t mStateVectorComponent = 0x228;
inline constexpr std::size_t mActorRotationComponent = 0x238;
#else
#error "unsupported HEADBOB_TARGET_BUILD"
#endif
}

}
