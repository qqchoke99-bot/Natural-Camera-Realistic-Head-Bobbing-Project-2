

#include "CameraOverhaulModule.hpp"

#include "core/memory/Hooks.hpp"
#include <cameraoverhaul/events/EventBus.hpp>
#include <cameraoverhaul/events/LocalPlayerTickEvent.hpp>
#include <cameraoverhaul/memory/Signatures.hpp>
#include <cameraoverhaul/sdk/world/Actor.hpp>

#include <chrono>
#include <cstdlib>
#include <string>
#include <cmath>
#include <cstdint>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;

constexpr float kForwardPitchGain = 0.45f;
constexpr float kVerticalPitchGain = 0.30f;

constexpr float kPitchHalfLife = 0.060f;
constexpr float kRollHalfLife = 0.075f;

constexpr std::uintptr_t kRotationOffset = 0x28;

struct Quat {
    float x, y, z, w;
};

float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

float dampStep(float smoothing, float dt) {
    if (smoothing <= 0.0001f) return 1.0f;
    float s2 = smoothing * smoothing;
    return 1.0f - std::pow(s2, dt);
}

float easeInOutCubic(float t) {
    if (t < 0.5f) return 4.0f * t * t * t;
    float f = -2.0f * t + 2.0f;
    return 1.0f - (f * f * f) * 0.5f;
}

float signf(float v) { return v < 0.0f ? -1.0f : 1.0f; }

Quat quatMul(const Quat& a, const Quat& b) {
    return Quat{
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z
    };
}

Quat axisAngle(float ax, float ay, float az, float angle) {
    float h = angle * 0.5f;
    float s = std::sin(h);
    return Quat{ax * s, ay * s, az * s, std::cos(h)};
}

Quat quatNormalize(const Quat& q) {
    float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1e-8f)) return Quat{0.0f, 0.0f, 0.0f, 1.0f};
    return Quat{q.x / n, q.y / n, q.z / n, q.w / n};
}

cameraoverhaul::sdk::Vec3 quatRotate(const Quat& q, float vx, float vy, float vz) {
    const float tx = 2.0f * (q.y * vz - q.z * vy);
    const float ty = 2.0f * (q.z * vx - q.x * vz);
    const float tz = 2.0f * (q.x * vy - q.y * vx);
    return {vx + q.w * tx + (q.y * tz - q.z * ty),
            vy + q.w * ty + (q.z * tx - q.x * tz),
            vz + q.w * tz + (q.x * ty - q.y * tx)};
}

float hashNoise(int i, int seed) {
    std::uint32_t h = static_cast<std::uint32_t>(i) * 374761393u
                    + static_cast<std::uint32_t>(seed) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    return (static_cast<float>(h & 0xFFFFFFu) / 8388607.5f) - 1.0f;
}

float noise1D(float x, int seed) {
    float fx = std::floor(x);
    int i = static_cast<int>(fx);
    float f = x - fx;
    float u = f * f * (3.0f - 2.0f * f);
    float a = hashNoise(i, seed);
    float b = hashNoise(i + 1, seed);
    return a + (b - a) * u;
}

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

struct Spring {
    float value = 0.0f;
    float velocity = 0.0f;

    void step(float target, float halfLife, float dt) {
        const float hl = halfLife < 1e-4f ? 1e-4f : halfLife;
        const float omega = 2.0f * (0.6931472f / hl);
        const float e = std::exp(-omega * dt);
        const float delta = value - target;
        const float tmp = (velocity + omega * delta) * dt;
        value = (delta + tmp) * e + target;
        velocity = (velocity - tmp * omega) * e;
    }

    void snap(float target) {
        value = target;
        velocity = 0.0f;
    }
};

struct CameraState {
    float prevYaw = 0.0f;
    bool  hasPrevYaw = false;

    float rollAccumulator = 0.0f;

    float targetRoll = 0.0f;
    float targetPitchVertical = 0.0f;
    float targetPitchForward = 0.0f;

    Spring roll;
    Spring pitchVertical;
    Spring pitchForward;

    float idleTime = 0.0f;
    float stepPhase = 0.0f;
    float bobYaw = 0.0f;
    float bobYawVel = 0.0f;
    float bobPitch = 0.0f;
    float bobPitchVel = 0.0f;
    float swayFade = 0.0f;

    cameraoverhaul::sdk::Vec3 lastPos{};
    cameraoverhaul::sdk::Vec3 velocity{};
    bool  hasLastPos = false;

    double lastTickTime = 0.0;
    double lastFrameTime = 0.0;

    void reset() { *this = CameraState{}; }
};

CameraState g_state;

// One malformed or stale value in config.json must not throw away the rest of
// the file - that used to reset every setting (including the preset) to its
// built-in default on the next launch.
template <typename T>
void readBool(const nlohmann::json& j, const char* key, T& out) {
    if (!j.contains(key)) return;
    const auto& value = j[key];
    if (value.is_boolean()) {
        out = value.get<bool>();
    } else if (value.is_number()) {
        out = value.get<double>() != 0.0;
    } else if (value.is_string()) {
        const std::string text = value.get<std::string>();
        out = (text == "true" || text == "1");
    }
}

template <typename T>
void readFloat(const nlohmann::json& j, const char* key, T& out) {
    if (!j.contains(key)) return;
    const auto& value = j[key];
    if (value.is_number()) {
        out = value.get<float>();
    } else if (value.is_string()) {
        char* end = nullptr;
        const std::string text = value.get<std::string>();
        const float parsed = std::strtof(text.c_str(), &end);
        if (end != text.c_str()) out = parsed;
    }
}

inline void readMode(const nlohmann::json& j, const char* key, std::string& out,
                     CameraOverhaulModule::HeadBobMode& kind) {
    if (!j.contains(key) || !j[key].is_string()) return;
    out = j[key].get<std::string>();
    kind = CameraOverhaulModule::parseHeadBobMode(out);
}


float springDamper(float& out, float& vel, float target, float dt, float hz, float damp) {
    hz = clampf(hz, 0.1f, 12.0f);
    damp = clampf(damp, 0.05f, 3.0f);
    const float omega = 6.2831855f * hz;
    const float k = omega * omega;
    const float c = 2.0f * damp * omega;
    // Semi-implicit Euler goes unstable once the step approaches 2/|lambda| -
    // a laggy frame (dt is clamped to 0.1s) is past that for the default recipe
    // and the bob springs exploded into shaking. Sub-step so every integration
    // step stays well inside the stability bound; normal frames take one step.
    float step = dt;
    const float maxStep = 0.2f / omega;
    while (step > maxStep) {
        vel += (k * (target - out) - c * vel) * maxStep;
        out += vel * maxStep;
        step -= maxStep;
    }
    vel += (k * (target - out) - c * vel) * step;
    out += vel * step;
    return out;
}

using CameraBlendTickFn = void (*)(void* component, void* blendState, float factor);
CameraBlendTickFn _cameraBlendTick_orig = nullptr;

void _cameraBlendTick_hook(void* component, void* blendState, float factor) {
    if (_cameraBlendTick_orig) {
        _cameraBlendTick_orig(component, blendState, factor);
    }
    CameraOverhaulModule::get().applyToCamera(component);
}

}

CameraOverhaulModule& CameraOverhaulModule::get() {
    static CameraOverhaulModule instance;
    return instance;
}

void CameraOverhaulModule::resetState() {
    g_state.reset();
}

void CameraOverhaulModule::setEnabled(bool state) {
    if (m_enabled == state) return;
    m_enabled = state;
    resetState();
}

void CameraOverhaulModule::init() {
    if (!m_hooked) {
        const auto addr = cameraoverhaul::memory::resolve(
            cameraoverhaul::memory::SignatureId::CameraBlendSystemTick);
        if (addr) {
            if (cameraoverhaul::hooks::install(reinterpret_cast<void*>(addr),
                                               reinterpret_cast<void*>(_cameraBlendTick_hook),
                                               reinterpret_cast<void**>(&_cameraBlendTick_orig))) {
                m_hooked = true;
            }
        }
    }

    cameraoverhaul::events::bus().subscribe<cameraoverhaul::events::LocalPlayerTickEvent>(
        [](cameraoverhaul::events::LocalPlayerTickEvent& event) {
            CameraOverhaulModule::get().onTick(event.player);
        });
}

void CameraOverhaulModule::applyToCamera(void* cameraComponent) {
    if (!m_enabled || !cameraComponent) return;

    auto* quat = reinterpret_cast<Quat*>(
        reinterpret_cast<std::uintptr_t>(cameraComponent) + kRotationOffset);

    const float len = std::sqrt(quat->x * quat->x + quat->y * quat->y +
                                quat->z * quat->z + quat->w * quat->w);
    if (!(len > 0.5f && len < 1.5f)) return;

    const double now = nowSeconds();
    float frameDt = 1.0f / 60.0f;
    if (g_state.lastFrameTime > 0.0) {
        frameDt = static_cast<float>(now - g_state.lastFrameTime);
    }
    g_state.lastFrameTime = now;
    frameDt = clampf(frameDt, 1.0f / 1000.0f, 0.1f);

    const float globalSmoothing = m_transitionSmoothing < 0.05f ? 0.05f : m_transitionSmoothing;

    g_state.pitchVertical.step(g_state.targetPitchVertical,
                               kPitchHalfLife * m_verticalPitchSmoothing * globalSmoothing,
                               frameDt);
    g_state.pitchForward.step(g_state.targetPitchForward,
                              kPitchHalfLife * m_forwardPitchSmoothing * globalSmoothing,
                              frameDt);
    g_state.roll.step(g_state.targetRoll,
                      kRollHalfLife * m_turningRollSmoothing * globalSmoothing,
                      frameDt);

    float pitchBias = 0.0f;
    float yawBias = 0.0f;
    float rollBias = 0.0f;

    // Preset profile: one gain on the whole cinematic layer (the bob has its
    // own recipe). Springs are linear, so scaling here matches scaling the
    // targets inside onTick and costs no extra work.
    const float camGain = cameraMotionGain();

    if (m_enablePitch) {
        pitchBias += (g_state.pitchVertical.value + g_state.pitchForward.value) * camGain * kDeg2Rad;
    }
    if (m_enableRoll) {
        rollBias += g_state.roll.value * camGain * kDeg2Rad;
    }

    if (m_enableSway && m_swayIntensity > 0.0f && g_state.swayFade > 0.0f) {
        const float t = static_cast<float>(now);
        const float freq = m_swayFrequency;
        const float amp = m_swayIntensity * camGain * g_state.swayFade;
        const float f = amp * amp * amp;
        pitchBias += noise1D(t * freq, 420) * f * 0.35f * kDeg2Rad;
        yawBias   += noise1D(t * freq, 1337) * f * 0.35f * kDeg2Rad;
        rollBias  += noise1D(t * freq, 6969) * f * 0.50f * kDeg2Rad;
    }

    // --- Realistic step head-bob (degrees -> radians) ---
    if (m_enableHeadBob) {
        // preset recipe x the master strength
        const HeadBobRecipe recipe = headBobRecipe();
        const float g = m_headBobStrength * recipe.strength;
        const float stepAmp = recipe.stepAmp;
        const float rate = recipe.rate;

        const float speed = std::sqrt(g_state.velocity.x * g_state.velocity.x +
                                      g_state.velocity.z * g_state.velocity.z);
        const float walkFactor = clampf(speed / 4.3f, 0.0f, 1.6f);
        if (walkFactor > 0.05f) {
            g_state.stepPhase += frameDt * (6.5f * rate) * walkFactor;
        }
        const float phase = g_state.stepPhase;
        // contralateral step: pitch dips each footfall, yaw sways side to side
        const float targetPitch = -std::sin(phase * 2.0f) * 1.15f * stepAmp * walkFactor * g;
        const float targetYaw   =  std::sin(phase) * 0.85f * stepAmp * walkFactor * g;
        springDamper(g_state.bobPitch, g_state.bobPitchVel, targetPitch, frameDt,
                     recipe.smoothHz, recipe.damping);
        springDamper(g_state.bobYaw, g_state.bobYawVel, targetYaw, frameDt,
                     recipe.smoothHz, recipe.damping);
        pitchBias += g_state.bobPitch * kDeg2Rad;
        yawBias   += g_state.bobYaw * kDeg2Rad;
    }

    if (!std::isfinite(pitchBias) || !std::isfinite(yawBias) || !std::isfinite(rollBias)) {
        return;
    }

    pitchBias = clampf(pitchBias, -0.7f, 0.7f);
    yawBias   = clampf(yawBias, -0.7f, 0.7f);
    rollBias  = clampf(rollBias, -0.7f, 0.7f);

    // The game's camera shake rolls the camera on all three axes; the roll is
    // ours. Measure the roll the GAME put on the camera - on the raw rotation,
    // before our own pitch and yaw, so their frame-to-frame motion can never
    // feed the correction - and take it back off around the game's view axis.
    // Looking straight up or down that axis is vertical and roll is a
    // singularity there, so the correction smoothly fades out instead.
    const cameraoverhaul::sdk::Vec3 gameAxis = quatRotate(*quat, 0.0f, 0.0f, 1.0f);
    const cameraoverhaul::sdk::Vec3 gameUp = quatRotate(*quat, 0.0f, 1.0f, 0.0f);

    float gameRoll = 0.0f;
    float hx = -gameAxis.x * gameAxis.y;
    float hy = 1.0f - gameAxis.y * gameAxis.y;
    float hz = -gameAxis.z * gameAxis.y;
    const float hLen = std::sqrt(hx * hx + hy * hy + hz * hz);
    if (hLen > 0.08f) {
        hx /= hLen;
        hy /= hLen;
        hz /= hLen;
        const float dotHU = clampf(hx * gameUp.x + hy * gameUp.y + hz * gameUp.z, -1.0f, 1.0f);
        const float crossV = (hy * gameUp.z - hz * gameUp.y) * gameAxis.x
                           + (hz * gameUp.x - hx * gameUp.z) * gameAxis.y
                           + (hx * gameUp.y - hy * gameUp.x) * gameAxis.z;
        const float t = clampf((hLen - 0.08f) / 0.17f, 0.0f, 1.0f);
        gameRoll = std::atan2(crossV, dotHU) * (t * t * (3.0f - 2.0f * t));
    }

    if (std::fabs(pitchBias) < 1e-6f &&
        std::fabs(yawBias) < 1e-6f &&
        std::fabs(rollBias) < 1e-6f &&
        std::fabs(gameRoll) < 1e-6f) {
        return;
    }

    Quat delta = axisAngle(1.0f, 0.0f, 0.0f, pitchBias);
    if (yawBias != 0.0f)  delta = quatMul(delta, axisAngle(0.0f, 1.0f, 0.0f, yawBias));
    if (rollBias != 0.0f) delta = quatMul(delta, axisAngle(0.0f, 0.0f, 1.0f, rollBias));
    if (gameRoll != 0.0f) delta = quatMul(axisAngle(0.0f, 0.0f, 1.0f, -gameRoll), delta);

    *quat = quatNormalize(quatMul(*quat, delta));
}

void CameraOverhaulModule::onTick(void* playerPtr) {
    if (!m_enabled || !playerPtr) return;

    auto* player = reinterpret_cast<cameraoverhaul::sdk::Player*>(playerPtr);

    const double now = nowSeconds();
    float dt = 0.05f;
    if (g_state.lastTickTime > 0.0) {
        dt = static_cast<float>(now - g_state.lastTickTime);
    }
    g_state.lastTickTime = now;
    dt = clampf(dt, 0.001f, 0.25f);

    const cameraoverhaul::sdk::Vec3 pos = player->position();
    if (!g_state.hasLastPos) {
        g_state.lastPos = pos;
        g_state.hasLastPos = true;
    }

    const cameraoverhaul::sdk::Vec3 rawVelocity{
        (pos.x - g_state.lastPos.x) / dt,
        (pos.y - g_state.lastPos.y) / dt,
        (pos.z - g_state.lastPos.z) / dt
    };
    g_state.lastPos = pos;

    const float blend = clampf(dt * 12.0f, 0.0f, 1.0f);
    g_state.velocity.x += (rawVelocity.x - g_state.velocity.x) * blend;
    g_state.velocity.y += (rawVelocity.y - g_state.velocity.y) * blend;
    g_state.velocity.z += (rawVelocity.z - g_state.velocity.z) * blend;

    const cameraoverhaul::sdk::Vec2 rot = player->rotation();
    const float yaw = rot.y;
    const float pitch = rot.x;
    if (!g_state.hasPrevYaw) {
        g_state.prevYaw = yaw;
        g_state.hasPrevYaw = true;
    }

    float yawDelta = g_state.prevYaw - yaw;
    while (yawDelta > 180.0f) yawDelta -= 360.0f;
    while (yawDelta < -180.0f) yawDelta += 360.0f;
    g_state.prevYaw = yaw;

    const float yawRad = yaw * kDeg2Rad;
    const float sinY = std::sin(yawRad);
    const float cosY = std::cos(yawRad);
    const float forwardX = g_state.velocity.x * cosY + g_state.velocity.z * sinY;
    const float forwardZ = -g_state.velocity.x * sinY + g_state.velocity.z * cosY;

    const float accumulation = 0.0048f * m_turningRollAccumulation;
    const float intensity = 1.25f * m_turningRollIntensity;
    const float decaySmoothing = 0.0825f * m_turningRollSmoothing;

    const float pitchScale = std::cos(pitch * kDeg2Rad);
    g_state.rollAccumulator = clampf(
        g_state.rollAccumulator + yawDelta * accumulation * pitchScale, -1.0f, 1.0f);
    g_state.rollAccumulator -= g_state.rollAccumulator * dampStep(decaySmoothing, dt);

    const float rollFromTurning =
        clampf(easeInOutCubic(std::fabs(g_state.rollAccumulator)), 0.0f, 1.0f)
        * intensity * signf(g_state.rollAccumulator);

    constexpr float kStrafeDeadzone = 0.25f;
    const float strafeSpeed = std::fabs(forwardX);
    float effectiveStrafe = 0.0f;
    if (strafeSpeed > kStrafeDeadzone) {
        effectiveStrafe = (strafeSpeed - kStrafeDeadzone) * signf(forwardX);
    }
    const float rollFromStrafing = effectiveStrafe * m_strafingRollIntensity;

    g_state.targetRoll = rollFromTurning + rollFromStrafing;

    float verticalTarget = g_state.velocity.y;
    if (std::fabs(verticalTarget) < 0.4f) verticalTarget = 0.0f;
    g_state.targetPitchVertical = verticalTarget * kVerticalPitchGain * m_verticalPitchIntensity;

    g_state.targetPitchForward = forwardZ * kForwardPitchGain * m_forwardPitchIntensity;

    const float speed = std::sqrt(g_state.velocity.x * g_state.velocity.x +
                                  g_state.velocity.z * g_state.velocity.z);
    if (speed < 0.05f) {
        g_state.idleTime += dt;
    } else {
        g_state.idleTime = 0.0f;
    }

    float fadeTarget = 0.0f;
    if (g_state.idleTime > m_swayFadeInDelay) {
        const float over = g_state.idleTime - m_swayFadeInDelay;
        fadeTarget = m_swayFadeInLength <= 0.0f ? 1.0f : clampf(over / m_swayFadeInLength, 0.0f, 1.0f);
    }
    const float fadeRate = fadeTarget > g_state.swayFade ? m_swayFadeInLength : m_swayFadeOutLength;
    const float fadeStep = fadeRate <= 0.0f ? 1.0f : clampf(dt / fadeRate, 0.0f, 1.0f);
    g_state.swayFade += (fadeTarget - g_state.swayFade) * fadeStep;
}

CameraOverhaulModule::HeadBobRecipe CameraOverhaulModule::headBobRecipe() const {
    // Default / Bodycam / Comfort are fixed recipes: strength comes from their
    // own slider, the rhythm is baked in so a preset always feels the same.
    // Custom is the one you build yourself, so it reads the rhythm sliders.
    switch (m_headBobModeKind) {
        case HeadBobMode::Bodycam:
            return {clampf(m_headBobStrengthBodycam, 0.0f, 3.0f), 1.10f, 1.05f, 1.75f, 1.25f};
        case HeadBobMode::Comfort:
            return {clampf(m_headBobStrengthComfort, 0.0f, 3.0f), 0.75f, 0.95f, 1.75f, 1.25f};
        case HeadBobMode::Custom:
            return {clampf(m_headBobStrengthCustom, 0.0f, 3.0f), 1.00f,
                    clampf(m_headBobStepRate, 0.05f, 10.0f),
                    clampf(m_headBobSmoothHz, 0.1f, 12.0f),
                    clampf(m_headBobDamping, 0.05f, 3.0f)};
        case HeadBobMode::Default:
        default:
            return {clampf(m_headBobStrengthDefault, 0.0f, 3.0f), 1.00f, 1.00f, 1.75f, 1.25f};
    }
}

float CameraOverhaulModule::cameraMotionGain() const {
    if (!m_presetScalesCameraMotion) return 1.0f;
    switch (m_headBobModeKind) {
        case HeadBobMode::Bodycam: return clampf(m_cameraMotionBodycam, 0.0f, 3.0f);
        case HeadBobMode::Comfort: return clampf(m_cameraMotionComfort, 0.0f, 3.0f);
        case HeadBobMode::Custom:  return clampf(m_cameraMotionCustom, 0.0f, 3.0f);
        case HeadBobMode::Default:
        default:                   return clampf(m_cameraMotionDefault, 0.0f, 3.0f);
    }
}

void CameraOverhaulModule::loadConfig(const nlohmann::json& j) {
    readBool(j, "enabled", m_enabled);
    readBool(j, "enablePitch", m_enablePitch);
    readFloat(j, "forwardPitchIntensity", m_forwardPitchIntensity);
    readFloat(j, "forwardPitchSmoothing", m_forwardPitchSmoothing);
    readFloat(j, "verticalPitchIntensity", m_verticalPitchIntensity);
    readFloat(j, "verticalPitchSmoothing", m_verticalPitchSmoothing);
    readBool(j, "enableRoll", m_enableRoll);
    readFloat(j, "turningRollIntensity", m_turningRollIntensity);
    readFloat(j, "turningRollAccumulation", m_turningRollAccumulation);
    readFloat(j, "turningRollSmoothing", m_turningRollSmoothing);
    readFloat(j, "strafingRollIntensity", m_strafingRollIntensity);
    readBool(j, "enableSway", m_enableSway);
    readFloat(j, "swayIntensity", m_swayIntensity);
    readFloat(j, "swayFrequency", m_swayFrequency);
    readFloat(j, "swayFadeInDelay", m_swayFadeInDelay);
    readFloat(j, "swayFadeInLength", m_swayFadeInLength);
    readFloat(j, "swayFadeOutLength", m_swayFadeOutLength);
    readFloat(j, "transitionSmoothing", m_transitionSmoothing);

    readBool(j, "enableHeadBob", m_enableHeadBob);
    readMode(j, "headBobMode", m_headBobMode, m_headBobModeKind);
    readFloat(j, "headBobStrength", m_headBobStrength);
    readFloat(j, "headBobStepRate", m_headBobStepRate);
    readFloat(j, "headBobSmoothHz", m_headBobSmoothHz);
    readFloat(j, "headBobDamping", m_headBobDamping);

    readFloat(j, "headBobStrengthDefault", m_headBobStrengthDefault);
    readFloat(j, "headBobStrengthBodycam", m_headBobStrengthBodycam);
    readFloat(j, "headBobStrengthComfort", m_headBobStrengthComfort);
    readFloat(j, "headBobStrengthCustom", m_headBobStrengthCustom);

    readBool(j, "presetScalesCameraMotion", m_presetScalesCameraMotion);
    readFloat(j, "cameraMotionDefault", m_cameraMotionDefault);
    readFloat(j, "cameraMotionBodycam", m_cameraMotionBodycam);
    readFloat(j, "cameraMotionComfort", m_cameraMotionComfort);
    readFloat(j, "cameraMotionCustom", m_cameraMotionCustom);

    // The parsed mode is the source of truth: keep the stored string in sync so
    // the flat (V1) menu can never show a preset the module is not using.
    m_headBobMode = [this] {
        switch (m_headBobModeKind) {
            case HeadBobMode::Bodycam: return std::string("bodycam");
            case HeadBobMode::Comfort: return std::string("comfort");
            case HeadBobMode::Custom:  return std::string("custom");
            case HeadBobMode::Default:
            default:                   return std::string("default");
        }
    }();
}

void CameraOverhaulModule::saveConfig(nlohmann::json& j) {
    j["enabled"]                 = m_enabled;
    j["enablePitch"]             = m_enablePitch;
    j["forwardPitchIntensity"]   = m_forwardPitchIntensity;
    j["forwardPitchSmoothing"]   = m_forwardPitchSmoothing;
    j["verticalPitchIntensity"]  = m_verticalPitchIntensity;
    j["verticalPitchSmoothing"]  = m_verticalPitchSmoothing;
    j["enableRoll"]              = m_enableRoll;
    j["turningRollIntensity"]    = m_turningRollIntensity;
    j["turningRollAccumulation"] = m_turningRollAccumulation;
    j["turningRollSmoothing"]    = m_turningRollSmoothing;
    j["strafingRollIntensity"]   = m_strafingRollIntensity;
    j["enableSway"]              = m_enableSway;
    j["swayIntensity"]           = m_swayIntensity;
    j["swayFrequency"]           = m_swayFrequency;
    j["swayFadeInDelay"]         = m_swayFadeInDelay;
    j["swayFadeInLength"]        = m_swayFadeInLength;
    j["swayFadeOutLength"]       = m_swayFadeOutLength;
    j["transitionSmoothing"]     = m_transitionSmoothing;

    j["enableHeadBob"]     = m_enableHeadBob;
    j["headBobMode"]       = m_headBobMode;
    j["headBobStrength"]   = m_headBobStrength;
    j["headBobStepRate"]   = m_headBobStepRate;
    j["headBobSmoothHz"]   = m_headBobSmoothHz;
    j["headBobDamping"]    = m_headBobDamping;

    j["headBobStrengthDefault"] = m_headBobStrengthDefault;
    j["headBobStrengthBodycam"] = m_headBobStrengthBodycam;
    j["headBobStrengthComfort"] = m_headBobStrengthComfort;
    j["headBobStrengthCustom"]  = m_headBobStrengthCustom;

    j["presetScalesCameraMotion"] = m_presetScalesCameraMotion;
    j["cameraMotionDefault"] = m_cameraMotionDefault;
    j["cameraMotionBodycam"] = m_cameraMotionBodycam;
    j["cameraMotionComfort"] = m_cameraMotionComfort;
    j["cameraMotionCustom"]  = m_cameraMotionCustom;
}

