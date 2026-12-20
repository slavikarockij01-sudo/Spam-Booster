#include <Geode/Geode.hpp>
#include <Geode/modify/PlayerObject.hpp>

#include <algorithm>
#include <cmath>
#include <deque>

using namespace geode::prelude;

namespace {
    struct PendingInput {
        bool down;
        float dueTime;
    };

    constexpr float kMaxDelaySeconds = 0.100f;

    bool g_forwardingInput = false;

    float clampFinite(float value, float low, float high, float fallback) {
        if (!std::isfinite(value))
            return fallback;
        return std::clamp(value, low, high);
    }

    float selectedProfileMultiplier() {
        auto profile = Mod::get()->getSettingValue<std::string>("profile");
        if (profile == "Easy") return 1.0f;
        if (profile == "Advanced") return 2.0f;
        return 1.35f; // Balanced
    }
}

class $modify(SpamHelperPlayer, PlayerObject) {
    struct Fields {
        std::deque<PendingInput> pending;
        bool physicalDown = false;
        bool outputDown = false;
        bool spamActive = false;
        bool spamLatched = false;
        float clock = 0.0f;
        float nextSpamEdge = 0.0f;
    };

    bool assistanceEnabled() const {
        auto* mod = Mod::get();
        return mod->getSettingValue<bool>("enabled") &&
            mod->getSettingValue<bool>("wave-assist") &&
            m_isDart;
    }

    bool toggleActivation() const {
        return Mod::get()->getSettingValue<std::string>("activation-mode") == "Toggle";
    }

    float spamEdgeInterval(bool buttonDown) const {
        float cps = static_cast<float>(Mod::get()->getSettingValue<double>("max-cps"));
        cps = clampFinite(cps, 1.0f, 30.0f, 12.0f);
        float pressRatio = static_cast<float>(Mod::get()->getSettingValue<double>("press-ratio"));
        pressRatio = clampFinite(pressRatio, 0.1f, 0.9f, 0.5f);
        return (buttonDown ? pressRatio : 1.0f - pressRatio) / cps;
    }

    float effectiveDelay(bool isRelease) const {
        auto* mod = Mod::get();
        if (!assistanceEnabled()) {
            return 0.0f;
        }

        if (isRelease && !mod->getSettingValue<bool>("release-control"))
            return 0.0f;

        float delayMs = static_cast<float>(mod->getSettingValue<double>("input-delay"));
        float precision = static_cast<float>(mod->getSettingValue<double>("input-precision"));
        float multiplier = static_cast<float>(mod->getSettingValue<double>("spam-multiplier"));

        // Profiles provide a stable baseline for physical-input timing.
        multiplier *= selectedProfileMultiplier();
        multiplier = clampFinite(multiplier, 0.5f, 5.0f, 1.0f);
        precision = clampFinite(precision, 0.0f, 30.0f, 0.0f);
        delayMs = clampFinite(delayMs, 0.0f, 100.0f, 0.0f);

        const float precisionMs = precision / multiplier;
        return std::clamp((delayMs + precisionMs) / 1000.0f, 0.0f, kMaxDelaySeconds);
    }

    void enqueueOrForward(bool down) {
        const float delay = effectiveDelay(!down);
        if (delay <= 0.0f) {
            m_fields->pending.clear();
            forwardInput(down);
            return;
        }

        // Preserve every physical edge and its order. Duplicate states are ignored;
        // no extra press/release edges are ever manufactured.
        const bool lastQueuedState = m_fields->pending.empty()
            ? m_fields->outputDown
            : m_fields->pending.back().down;
        if (lastQueuedState == down)
            return;

        m_fields->pending.push_back({down, m_fields->clock + delay});
    }

    void forwardInput(bool down) {
        if (m_fields->outputDown == down)
            return;

        g_forwardingInput = true;
        if (down)
            PlayerObject::pushButton(PlayerButton::Jump);
        else
            PlayerObject::releaseButton(PlayerButton::Jump);
        g_forwardingInput = false;

        m_fields->outputDown = down;
    }

    bool pushButton(PlayerButton button) {
        if (button != PlayerButton::Jump || g_forwardingInput) {
            return PlayerObject::pushButton(button);
        }

        const bool wasDown = m_fields->physicalDown;
        m_fields->physicalDown = true;

        if (!assistanceEnabled()) {
            m_fields->outputDown = true;
            return PlayerObject::pushButton(button);
        }

        auto* mod = Mod::get();
        if (mod->getSettingValue<bool>("auto-spam")) {
            if (wasDown)
                return true;

            if (toggleActivation()) {
                m_fields->spamLatched = !m_fields->spamLatched;
                m_fields->pending.clear();
                m_fields->spamActive = m_fields->spamLatched;
                if (m_fields->spamLatched) {
                    forwardInput(true);
                    m_fields->nextSpamEdge = m_fields->clock + spamEdgeInterval(true);
                } else {
                    forwardInput(false);
                }
                return true;
            }

            m_fields->pending.clear();
            m_fields->spamActive = true;
            forwardInput(true);
            m_fields->nextSpamEdge = m_fields->clock + spamEdgeInterval(true);
            return true;
        }

        m_fields->spamActive = false;
        enqueueOrForward(true);
        return true;
    }

    bool releaseButton(PlayerButton button) {
        if (button != PlayerButton::Jump || g_forwardingInput) {
            return PlayerObject::releaseButton(button);
        }

        m_fields->physicalDown = false;
        if (!assistanceEnabled()) {
            m_fields->outputDown = false;
            return PlayerObject::releaseButton(button);
        }

        if (Mod::get()->getSettingValue<bool>("auto-spam")) {
            if (toggleActivation())
                return true;

            m_fields->pending.clear();
            m_fields->spamActive = false;
            forwardInput(false);
            return true;
        }

        m_fields->spamActive = false;
        enqueueOrForward(false);
        return true;
    }

    void releaseAllButtons() {
        PlayerObject::releaseAllButtons();
        if (!g_forwardingInput) {
            m_fields->pending.clear();
            m_fields->physicalDown = false;
            m_fields->outputDown = false;
            m_fields->spamActive = false;
            m_fields->spamLatched = false;
        }
    }

    void update(float dt) {
        PlayerObject::update(dt);

        if (!std::isfinite(dt) || dt <= 0.0f)
            return;

        m_fields->clock += dt;

        const bool assistEnabled = assistanceEnabled();
        const bool autoSpam = assistEnabled &&
            Mod::get()->getSettingValue<bool>("auto-spam");

        if (autoSpam) {
            const bool toggleMode = toggleActivation();
            if (!toggleMode)
                m_fields->spamLatched = false;
            const bool spamRequested = toggleMode
                ? m_fields->spamLatched
                : m_fields->physicalDown;
            m_fields->pending.clear();
            if (!spamRequested) {
                m_fields->spamActive = false;
                if (m_fields->outputDown)
                    forwardInput(false);
                return;
            }

            if (!m_fields->spamActive) {
                m_fields->spamActive = true;
                m_fields->nextSpamEdge = m_fields->clock + spamEdgeInterval(true);
                if (!m_fields->outputDown)
                    forwardInput(true);
            } else if (m_fields->clock >= m_fields->nextSpamEdge) {
                const bool nextDown = !m_fields->outputDown;
                forwardInput(nextDown);
                m_fields->nextSpamEdge = m_fields->clock + spamEdgeInterval(nextDown);
            }
            return;
        }

        m_fields->spamLatched = false;
        if (m_fields->spamActive) {
            m_fields->spamActive = false;
            m_fields->pending.clear();
            if (m_fields->outputDown != m_fields->physicalDown)
                forwardInput(m_fields->physicalDown);
        }

        if (!assistEnabled) {
            m_fields->spamLatched = false;
            m_fields->pending.clear();
            if (m_fields->outputDown != m_fields->physicalDown)
                forwardInput(m_fields->physicalDown);
            return;
        }

        while (!m_fields->pending.empty() &&
               m_fields->pending.front().dueTime <= m_fields->clock) {
            const bool down = m_fields->pending.front().down;
            m_fields->pending.pop_front();
            forwardInput(down);
        }
    }
};

$on_mod(Loaded) {
    log::info("Wave Spam Booster loaded");
}
