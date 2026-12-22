#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <vector>

using namespace geode::prelude;

struct MacroInput {
    int frame;
    int button;
    bool push;
    bool player1;
};

enum class BotMode {
    Disabled,
    Record,
    Playback
};

static BotMode g_mode = BotMode::Disabled;
static int g_currentFrame = 0;
static size_t g_playbackIndex = 0;
static std::vector<MacroInput> g_macro;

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

class $modify(BotPlayLayer, PlayLayer) {
    void resetLevel() {
        PlayLayer::resetLevel();
        g_currentFrame = 0;
        g_playbackIndex = 0;
        if (g_mode == BotMode::Record && !m_isPracticeMode) {
            g_macro.clear();
        }
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto label = CCLabelBMFont::create(getModeText(), "bigFont.fnt");
        label->setScale(0.45f);

        auto btn = CCMenuItemSpriteExtra::create(
            label,
            this,
            menu_selector(BotPauseLayer::onToggleBot)
        );

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({CCDirector::sharedDirector()->getWinSize().width / 2, 35.f});
        this->addChild(menu);
    }

    const char* getModeText() {
        if (g_mode == BotMode::Record) return "Bot: RECORDING";
        if (g_mode == BotMode::Playback) return "Bot: PLAYBACK";
        return "Bot: OFF";
    }

    void onToggleBot(CCObject* sender) {
        if (g_mode == BotMode::Disabled) {
            g_macro.clear();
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
};
