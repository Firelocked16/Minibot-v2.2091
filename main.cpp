#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <vector>
#include <cstdio>

using namespace geode::prelude;

struct MacroInput {
    int frame;
    int button;
    bool push;
    bool player1;
};

struct CheckpointData {
    int frame;
    size_t macroSize;
};

enum class BotMode {
    Disabled,
    Record,
    Playback
};

static BotMode g_mode = BotMode::Disabled;
static int g_currentFrame = 0;
static size_t g_playbackIndex = 0;
static float g_speed = 1.0f;
static std::vector<MacroInput> g_macro;
static std::vector<CheckpointData> g_checkpoints;

// Speedhack hook
class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        CCScheduler::update(dt * g_speed);
    }
};

// Physics tick & input hook
class $modify(BotGameLayer, GJBaseGameLayer) {
    void processCommands(float dt) {
        if (g_mode == BotMode::Playback) {
            while (g_playbackIndex < g_macro.size() && g_macro[g_playbackIndex].frame <= g_currentFrame) {
                auto& action = g_macro[g_playbackIndex];
                GJBaseGameLayer::handleButton(action.push, action.button, action.player1);
                g_playbackIndex++;
            }
        }
        GJBaseGameLayer::processCommands(dt);
        if (g_mode != BotMode::Disabled) {
            g_currentFrame++;
        }
    }

    void handleButton(bool push, int button, bool player1) {
        if (g_mode == BotMode::Playback) {
            return;
        }
        if (g_mode == BotMode::Record) {
            g_macro.push_back({g_currentFrame, button, push, player1});
        }
        GJBaseGameLayer::handleButton(push, button, player1);
    }
};

// Practice Mode checkpoint & level reset handling
class $modify(BotPlayLayer, PlayLayer) {
    void resetLevel() {
        PlayLayer::resetLevel();

        if (m_isPracticeMode && !g_checkpoints.empty()) {
            auto& cp = g_checkpoints.back();
            g_currentFrame = cp.frame;
            if (g_mode == BotMode::Record) {
                if (g_macro.size() > cp.macroSize) {
                    g_macro.resize(cp.macroSize);
                }
                // Release held buttons on respawn so inputs don't stick
                g_macro.push_back({g_currentFrame, 1, false, true});
                g_macro.push_back({g_currentFrame, 1, false, false});
            } else if (g_mode == BotMode::Playback) {
                g_playbackIndex = cp.macroSize;
            }
        } else {
            g_currentFrame = 0;
            g_playbackIndex = 0;
            g_checkpoints.clear();
            if (g_mode == BotMode::Record) {
                g_macro.clear();
            }
        }
    }

    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        g_checkpoints.push_back({g_currentFrame, g_macro.size()});
    }

    void removeLastCheckpoint() {
        PlayLayer::removeLastCheckpoint();
        if (!g_checkpoints.empty()) {
            g_checkpoints.pop_back();
        }
    }
};

// Pause menu buttons in top-left with high Z-order so nothing covers them
class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto winSize = CCDirector::sharedDirector()->getWinSize();

        auto modeLabel = CCLabelBMFont::create(getModeText(), "bigFont.fnt");
        modeLabel->setScale(0.45f);
        auto modeBtn = CCMenuItemSpriteExtra::create(
            modeLabel,
            this,
            menu_selector(BotPauseLayer::onToggleBot)
        );
        modeBtn->setPosition({0.f, 0.f});

        auto speedLabel = CCLabelBMFont::create(getSpeedText(), "bigFont.fnt");
        speedLabel->setScale(0.45f);
        auto speedBtn = CCMenuItemSpriteExtra::create(
            speedLabel,
            this,
            menu_selector(BotPauseLayer::onToggleSpeed)
        );
        speedBtn->setPosition({0.f, -22.f});

        auto menu = CCMenu::create();
        menu->addChild(modeBtn);
        menu->addChild(speedBtn);
        menu->setPosition({95.f, winSize.height - 25.f});
        menu->setZOrder(100);
        this->addChild(menu);
    }

    const char* getModeText() {
        if (g_mode == BotMode::Record) return "Bot: RECORD";
        if (g_mode == BotMode::Playback) return "Bot: PLAY";
        return "Bot: OFF";
    }

    const char* getSpeedText() {
        static char buf[32];
        std::snprintf(buf, sizeof(buf), "Speed: %.2fx", g_speed);
        return buf;
    }

    void onToggleBot(CCObject* sender) {
        if (g_mode == BotMode::Disabled) {
            g_macro.clear();
            g_checkpoints.clear();
            g_mode = BotMode::Record;
        } else if (g_mode == BotMode::Record) {
            g_mode = BotMode::Playback;
        } else {
            g_mode = BotMode::Disabled;
        }

        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        auto label = static_cast<CCLabelBMFont*>(btn->getNormalImage());
        label->setString(getModeText());
    }

    void onToggleSpeed(CCObject* sender) {
        if (g_speed > 0.9f) g_speed = 0.5f;
        else if (g_speed > 0.4f) g_speed = 0.25f;
        else if (g_speed > 0.2f) g_speed = 0.1f;
        else g_speed = 1.0f;

        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        auto label = static_cast<CCLabelBMFont*>(btn->getNormalImage());
        label->setString(getSpeedText());
    }
};
