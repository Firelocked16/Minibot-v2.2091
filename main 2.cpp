#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <vector>
#include <deque>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>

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
static double g_speed = 1.0;

static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_noclip = false;
static bool g_noSpikes = false;
static bool g_jumpHack = false;
static bool g_freezePlayer = false;
static bool g_safeMode = false;
static bool g_unlockIcons = false;
static bool g_layoutMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_hideAttempts = false;
static bool g_showHud = true;

static bool g_frameStepActive = false;
static bool g_frameStepPending = false;

static int g_noclipTotalTicks = 0;
static int g_noclipDeathTicks = 0;
static std::deque<double> g_clickTimestamps;
static double g_sessionClock = 0.0;

static std::vector<MacroInput> g_macro;
static std::vector<CheckpointData> g_checkpoints;

class MiniBotPopup;
static MiniBotPopup* g_activePopup = nullptr;

static std::filesystem::path getMacroPath() {
    auto dir = Mod::get()->getConfigDir();
    std::error_code ec;
    geode::utils::file::createDirectoryAll(dir);
    return std::filesystem::path(dir.string()) / "macro.mbot";
}

static void saveMacro() {
    std::ofstream out(getMacroPath());
    if (!out.is_open()) return;
    out << g_macro.size() << "\n";
    for (const auto& m : g_macro) {
        out << m.frame << " " << m.button << " " << (m.push ? 1 : 0) << " " << (m.player1 ? 1 : 0) << "\n";
    }
}

static void loadMacro() {
    std::ifstream in(getMacroPath());
    if (!in.is_open()) return;
    size_t n = 0;
    if (!(in >> n)) return;
    g_macro.clear();
    g_macro.reserve(n);
    for (size_t i = 0; i < n; i++) {
        int f, b, p, p1;
        if (in >> f >> b >> p >> p1) {
            g_macro.push_back({f, b, p != 0, p1 != 0});
        }
    }
}

static double getNoclipAccuracy() {
    if (g_noclipTotalTicks <= 0) return 100.0;
    int alive = std::max(0, g_noclipTotalTicks - g_noclipDeathTicks);
    return (static_cast<double>(alive) / static_cast<double>(g_noclipTotalTicks)) * 100.0;
}

static int getCurrentCPS() {
    while (!g_clickTimestamps.empty() && (g_sessionClock - g_clickTimestamps.front()) > 1.0) {
        g_clickTimestamps.pop_front();
    }
    return static_cast<int>(g_clickTimestamps.size());
}

// Guaranteed visible CCSprite button: pure white base + inverted solid black inner square
static CCSprite* createWhiteCircleBlackSquareSprite() {
    auto outer = CCSprite::createWithSpriteFrameName("GJ_button_04.png");
    if (!outer) {
        outer = CCSprite::createWithSpriteFrameName("GJ_button_01.png");
    }
    outer->setColor(ccc3(255, 255, 255));
    outer->setScale(0.78f);

    auto inner = CCSprite::createWithSpriteFrameName("GJ_square01.png");
    if (!inner) {
        inner = CCSprite::createWithSpriteFrameName("GJ_button_04.png");
    }
    inner->setColor(ccc3(12, 12, 12));
    auto outSz = outer->getContentSize();
    auto inSz = inner->getContentSize();
    if (inSz.width > 0.f) {
        inner->setScale((outSz.width * 0.42f) / inSz.width);
    }
    inner->setPosition({outSz.width / 2.f, outSz.height / 2.f});
    outer->addChild(inner, 5);

    return outer;
}

class MiniBotPopup : public geode::Popup {
protected:
    CCLayer* m_tabContainer = nullptr;
    CCLabelBMFont* m_footerLabel = nullptr;
    int m_currentTab = 0;

    bool setup() {
        this->setTitle("MINIBOT STUDIO");

        if (m_bgSprite) {
            m_bgSprite->setColor(ccc3(245, 245, 245));
        }
        if (m_title) {
            m_title->setColor(ccc3(15, 15, 15));
        }

        auto winSize = m_mainLayer->getContentSize();
        buildTabBar(winSize.width, winSize.height);

        m_tabContainer = CCLayer::create();
        m_mainLayer->addChild(m_tabContainer);

        m_footerLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_footerLabel->setColor(ccc3(20, 20, 20));
        m_footerLabel->setScale(0.62f);
        m_footerLabel->setPosition({winSize.width / 2.f, 16.f});
        m_mainLayer->addChild(m_footerLabel);

        switchTab(0);
        this->scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        g_activePopup = nullptr;
        Popup::onClose(sender);
    }

    void buildTabBar(float w, float h) {
        const char* tabNames[4] = {"Bot", "Speed / Step", "Player", "Visual / Utility"};
        float usableW = w - 24.f;
        float tabW = usableW / 4.f;

        auto tabMenu = CCMenu::create();
        tabMenu->setPosition({12.f, h - 52.f});
        m_mainLayer->addChild(tabMenu);

        for (int i = 0; i < 4; i++) {
            bool active = (m_currentTab == i);
            auto spr = CCSprite::createWithSpriteFrameName("GJ_square01.png");
            spr->setColor(active ? ccc3(18, 18, 18) : ccc3(215, 215, 215));
            auto sSz = spr->getContentSize();
            if (sSz.width > 0.f && sSz.height > 0.f) {
                spr->setScaleX((tabW - 4.f) / sSz.width);
                spr->setScaleY(22.f / sSz.height);
            }

            auto holder = CCNode::create();
            holder->setContentSize({tabW - 4.f, 22.f});
            spr->setPosition({(tabW - 4.f) / 2.f, 11.f});
            holder->addChild(spr);

            auto lbl = CCLabelBMFont::create(tabNames[i], "bigFont.fnt");
            lbl->setColor(active ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
            lbl->setScale(0.30f);
            lbl->setPosition({(tabW - 4.f) / 2.f, 11.f});
            holder->addChild(lbl, 2);

            auto item = CCMenuItemSpriteExtra::create(holder, this, menu_selector(MiniBotPopup::onSelectTab));
            item->setTag(i);
            item->setPosition({tabW * i + tabW / 2.f, 11.f});
            tabMenu->addChild(item);
        }
    }

    void addInvertedToggle(CCMenu* menu, const char* name, bool state, CCPoint pos, SEL_MenuHandler cb) {
        float w = 180.f;
        float h = 26.f;

        auto holder = CCNode::create();
        holder->setContentSize({w, h});

        auto spr = CCSprite::createWithSpriteFrameName("GJ_square01.png");
        spr->setColor(state ? ccc3(18, 18, 18) : ccc3(220, 220, 220));
        auto sSz = spr->getContentSize();
        if (sSz.width > 0.f && sSz.height > 0.f) {
            spr->setScaleX(w / sSz.width);
            spr->setScaleY(h / sSz.height);
        }
        spr->setPosition({w / 2.f, h / 2.f});
        holder->addChild(spr);

        auto lbl = CCLabelBMFont::create(name, "bigFont.fnt");
        lbl->setColor(state ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
        lbl->setScale(0.32f);
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setPosition({8.f, h / 2.f});
        holder->addChild(lbl, 2);

        auto stateLbl = CCLabelBMFont::create(state ? "ON" : "OFF", "bigFont.fnt");
        stateLbl->setColor(state ? ccc3(255, 255, 255) : ccc3(95, 95, 95));
        stateLbl->setScale(0.30f);
        stateLbl->setAnchorPoint({1.f, 0.5f});
        stateLbl->setPosition({w - 8.f, h / 2.f});
        holder->addChild(stateLbl, 2);

        auto btn = CCMenuItemSpriteExtra::create(holder, this, cb);
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void addActionChip(CCMenu* menu, const char* title, CCPoint pos, SEL_MenuHandler cb, float w = 180.f) {
        float h = 26.f;
        auto holder = CCNode::create();
        holder->setContentSize({w, h});

        auto spr = CCSprite::createWithSpriteFrameName("GJ_square01.png");
        spr->setColor(ccc3(22, 22, 22));
        auto sSz = spr->getContentSize();
        if (sSz.width > 0.f && sSz.height > 0.f) {
            spr->setScaleX(w / sSz.width);
            spr->setScaleY(h / sSz.height);
        }
        spr->setPosition({w / 2.f, h / 2.f});
        holder->addChild(spr);

        auto lbl = CCLabelBMFont::create(title, "bigFont.fnt");
        lbl->setColor(ccc3(255, 255, 255));
        lbl->setScale(0.32f);
        lbl->setPosition({w / 2.f, h / 2.f});
        holder->addChild(lbl, 2);

        auto btn = CCMenuItemSpriteExtra::create(holder, this, cb);
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void switchTab(int tab) {
        m_currentTab = tab;
        auto winSize = m_mainLayer->getContentSize();
        m_tabContainer->removeAllChildren();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_tabContainer->addChild(menu);

        float colL = winSize.width * 0.28f;
        float colR = winSize.width * 0.72f;

        if (tab == 0) {
            const char* modeStr = (g_mode == BotMode::Record) ? "Mode: RECORD" :
                                  (g_mode == BotMode::Playback) ? "Mode: PLAYBACK" : "Mode: OFF";
            addActionChip(menu, modeStr, {colL, 165.f}, menu_selector(MiniBotPopup::onCycleBotMode));
            addActionChip(menu, "Clear Macro", {colR, 165.f}, menu_selector(MiniBotPopup::onClearMacro));

            addInvertedToggle(menu, "Practice Fix", g_practiceFix, {colL, 130.f}, menu_selector(MiniBotPopup::onTogglePracticeFix));
            addInvertedToggle(menu, "Ignore Input", g_ignoreInput, {colR, 130.f}, menu_selector(MiniBotPopup::onToggleIgnoreInput));

            addActionChip(menu, "Save .mbot", {colL, 95.f}, menu_selector(MiniBotPopup::onSaveMacro));
            addActionChip(menu, "Load .mbot", {colR, 95.f}, menu_selector(MiniBotPopup::onLoadMacro));
        }
        else if (tab == 1) {
            auto speedTitle = CCLabelBMFont::create("Speed Multiplier", "bigFont.fnt");
            speedTitle->setColor(ccc3(20, 20, 20));
            speedTitle->setScale(0.38f);
            speedTitle->setPosition({winSize.width / 2.f, 175.f});
            m_tabContainer->addChild(speedTitle);

            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.12g", g_speed);
            auto input = TextInput::create(210.f, "Enter speed...", "chatFont.fnt");
            input->setString(buf);
            input->setCommonFilter(CommonFilter::Float);
            input->setPosition({winSize.width * 0.38f, 145.f});
            input->setCallback([](const std::string& str) {
                if (str.empty()) return;
                char* end = nullptr;
                double val = std::strtod(str.c_str(), &end);
                if (end != str.c_str() && std::isfinite(val)) {
                    g_speed = std::clamp(val, 0.0000000000000000001, 700000000.0);
                }
            });
            m_tabContainer->addChild(input);

            addActionChip(menu, "Reset 1.0x", {winSize.width * 0.78f, 145.f}, menu_selector(MiniBotPopup::onResetSpeed), 100.f);

            addInvertedToggle(menu, "Frame Stepper", g_frameStepActive, {colL, 100.f}, menu_selector(MiniBotPopup::onToggleFrameStep));
            addActionChip(menu, "Step +1 Tick", {colR, 100.f}, menu_selector(MiniBotPopup::onStepOneFrame));
        }
        else if (tab == 2) {
            addInvertedToggle(menu, "Noclip", g_noclip, {colL, 165.f}, menu_selector(MiniBotPopup::onToggleNoclip));
            addInvertedToggle(menu, "No Spikes", g_noSpikes, {colR, 165.f}, menu_selector(MiniBotPopup::onToggleNoSpikes));

            addInvertedToggle(menu, "Jump Hack", g_jumpHack, {colL, 130.f}, menu_selector(MiniBotPopup::onToggleJumpHack));
            addInvertedToggle(menu, "Freeze Player", g_freezePlayer, {colR, 130.f}, menu_selector(MiniBotPopup::onToggleFreeze));

            addInvertedToggle(menu, "Safe Mode", g_safeMode, {colL, 95.f}, menu_selector(MiniBotPopup::onToggleSafeMode));
            addActionChip(menu, "Instant Complete", {colR, 95.f}, menu_selector(MiniBotPopup::onInstantComplete));

            addActionChip(menu, "Reset Noclip Acc", {colL, 60.f}, menu_selector(MiniBotPopup::onResetAcc));
        }
        else if (tab == 3) {
            addInvertedToggle(menu, "CPS & Acc HUD", g_showHud, {colL, 165.f}, menu_selector(MiniBotPopup::onToggleHud));
            addInvertedToggle(menu, "Layout Mode", g_layoutMode, {colR, 165.f}, menu_selector(MiniBotPopup::onToggleLayout));

            addInvertedToggle(menu, "No Pulse", g_noPulse, {colL, 130.f}, menu_selector(MiniBotPopup::onToggleNoPulse));
            addInvertedToggle(menu, "No Glow", g_noGlow, {colR, 130.f}, menu_selector(MiniBotPopup::onToggleNoGlow));

            addInvertedToggle(menu, "Hide Attempts", g_hideAttempts, {colL, 95.f}, menu_selector(MiniBotPopup::onToggleHideAttempts));
            addInvertedToggle(menu, "Unlock All Icons", g_unlockIcons, {colR, 95.f}, menu_selector(MiniBotPopup::onToggleUnlockIcons));
        }
    }

    void update(float) override {
        if (!m_footerLabel) return;
        char buf[128];
        std::snprintf(
            buf, sizeof(buf),
            "Tick: %d | Inputs: %zu | CPS: %d | Acc: %.2f%% | Speed: %.6gx",
            g_currentFrame, g_macro.size(), getCurrentCPS(), getNoclipAccuracy(), g_speed
        );
        m_footerLabel->setString(buf);
    }

    void onSelectTab(CCObject* sender) {
        int tag = sender->getTag();
        m_currentTab = tag;
        auto winSize = m_mainLayer->getContentSize();
        m_mainLayer->removeAllChildren();
        buildTabBar(winSize.width, winSize.height);
        m_tabContainer = CCLayer::create();
        m_mainLayer->addChild(m_tabContainer);
        m_footerLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_footerLabel->setColor(ccc3(20, 20, 20));
        m_footerLabel->setScale(0.62f);
        m_footerLabel->setPosition({winSize.width / 2.f, 16.f});
        m_mainLayer->addChild(m_footerLabel);
        switchTab(tag);
    }

    void onCycleBotMode(CCObject*) {
        if (g_mode == BotMode::Disabled) g_mode = BotMode::Record;
        else if (g_mode == BotMode::Record) g_mode = BotMode::Playback;
        else g_mode = BotMode::Disabled;
        switchTab(0);
    }
    void onClearMacro(CCObject*) {
        g_macro.clear();
        g_checkpoints.clear();
        g_currentFrame = 0;
        g_playbackIndex = 0;
        switchTab(0);
    }
    void onTogglePracticeFix(CCObject*) { g_practiceFix = !g_practiceFix; switchTab(0); }
    void onToggleIgnoreInput(CCObject*) { g_ignoreInput = !g_ignoreInput; switchTab(0); }
    void onSaveMacro(CCObject*) {
        saveMacro();
        FLAlertLayer::create("MiniBot", "Saved macro to macro.mbot", "OK")->show();
    }
    void onLoadMacro(CCObject*) {
        loadMacro();
        switchTab(0);
        FLAlertLayer::create("MiniBot", "Loaded macro.mbot", "OK")->show();
    }
    void onResetSpeed(CCObject*) { g_speed = 1.0; switchTab(1); }
    void onToggleFrameStep(CCObject*) { g_frameStepActive = !g_frameStepActive; switchTab(1); }
    void onStepOneFrame(CCObject*) {
        g_frameStepActive = true;
        g_frameStepPending = true;
        if (auto pl = PlayLayer::get()) {
            pl->resume();
        }
        this->onClose(nullptr);
    }
    void onToggleNoclip(CCObject*) { g_noclip = !g_noclip; switchTab(2); }
    void onToggleNoSpikes(CCObject*) { g_noSpikes = !g_noSpikes; switchTab(2); }
    void onToggleJumpHack(CCObject*) { g_jumpHack = !g_jumpHack; switchTab(2); }
    void onToggleFreeze(CCObject*) { g_freezePlayer = !g_freezePlayer; switchTab(2); }
    void onToggleSafeMode(CCObject*) { g_safeMode = !g_safeMode; switchTab(2); }
    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            this->onClose(nullptr);
            pl->playEndAnimationToPos({0.f, 0.f});
        }
    }
    void onResetAcc(CCObject*) {
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;
        switchTab(2);
    }
    void onToggleHud(CCObject*) { g_showHud = !g_showHud; switchTab(3); }
    void onToggleLayout(CCObject*) { g_layoutMode = !g_layoutMode; switchTab(3); }
    void onToggleNoPulse(CCObject*) { g_noPulse = !g_noPulse; switchTab(3); }
    void onToggleNoGlow(CCObject*) { g_noGlow = !g_noGlow; switchTab(3); }
    void onToggleHideAttempts(CCObject*) { g_hideAttempts = !g_hideAttempts; switchTab(3); }
    void onToggleUnlockIcons(CCObject*) { g_unlockIcons = !g_unlockIcons; switchTab(3); }

public:
    static MiniBotPopup* create() {
        auto ret = new MiniBotPopup();
        if (ret && ret->init(420.f, 250.f)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

static void toggleMiniBotPopup() {
    if (g_activePopup) {
        g_activePopup->removeFromParent();
        g_activePopup = nullptr;
    } else {
        auto pop = MiniBotPopup::create();
        g_activePopup = pop;
        pop->show();
    }
}

class $modify(BotKeyboard, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        if (down && !repeat && key == KEY_Tab) {
            toggleMiniBotPopup();
            return true;
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);
    }
};

class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        g_sessionClock += static_cast<double>(dt);
        if (g_frameStepActive) {
            if (g_frameStepPending) {
                g_frameStepPending = false;
                CCScheduler::update(1.0f / 240.0f);
            }
            return;
        }
        double effectiveDt = static_cast<double>(dt) * g_speed;
        if (effectiveDt > 0.25) effectiveDt = 0.25;
        CCScheduler::update(static_cast<float>(effectiveDt));
    }
};

class $modify(BotGameLayer, GJBaseGameLayer) {
    void processCommands(float dt) {
        if (g_freezePlayer && m_player1) {
            return;
        }

        if (g_mode == BotMode::Playback) {
            while (g_playbackIndex < g_macro.size() && g_macro[g_playbackIndex].frame <= g_currentFrame) {
                auto& action = g_macro[g_playbackIndex];
                GJBaseGameLayer::handleButton(action.push, action.button, action.player1);
                g_playbackIndex++;
            }
        }

        GJBaseGameLayer::processCommands(dt);

        if (g_jumpHack && m_player1) {
            m_player1->m_isOnGround = true;
        }

        if (g_mode != BotMode::Disabled) {
            g_currentFrame++;
        }
    }

    void handleButton(bool push, int button, bool player1) {
        if (push) {
            g_clickTimestamps.push_back(g_sessionClock);
        }
        if (g_mode == BotMode::Playback && g_ignoreInput) {
            return;
        }
        if (g_mode == BotMode::Record) {
            g_macro.push_back({g_currentFrame, button, push, player1});
        }
        GJBaseGameLayer::handleButton(push, button, player1);
    }

    void collisionCheckObjects(PlayerObject* player, gd::vector<GameObject*>* objs, int count, float dt) {
        if (g_noSpikes && objs) {
            for (int i = 0; i < count; i++) {
                auto obj = (*objs)[i];
                if (obj && obj->m_objectType == GameObjectType::Hazard) {
                    return;
                }
            }
        }
        GJBaseGameLayer::collisionCheckObjects(player, objs, count, dt);
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields {
        CCLabelBMFont* m_hudLabel = nullptr;
        bool m_diedThisTick = false;
    };

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        auto win = CCDirector::sharedDirector()->getWinSize();
        m_fields->m_hudLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_fields->m_hudLabel->setScale(0.6f);
        m_fields->m_hudLabel->setAnchorPoint({0.f, 1.f});
        m_fields->m_hudLabel->setPosition({10.f, win.height - 8.f});
        m_fields->m_hudLabel->setZOrder(500);
        this->addChild(m_fields->m_hudLabel);

        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        g_noclipTotalTicks++;
        if (m_fields->m_diedThisTick) {
            g_noclipDeathTicks++;
            m_fields->m_diedThisTick = false;
        }

        if (m_attemptLabel) {
            m_attemptLabel->setVisible(!g_hideAttempts);
        }

        if (m_fields->m_hudLabel) {
            m_fields->m_hudLabel->setVisible(g_showHud);
            if (g_showHud) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "CPS: %d  |  Acc: %.2f%%", getCurrentCPS(), getNoclipAccuracy());
                m_fields->m_hudLabel->setString(buf);
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        m_fields->m_diedThisTick = true;
        if (g_noclip) return;
        PlayLayer::destroyPlayer(player, obj);
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_frameStepActive = false;
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;

        if (g_practiceFix && m_isPracticeMode && !g_checkpoints.empty()) {
            auto& cp = g_checkpoints.back();
            g_currentFrame = cp.frame;
            if (g_mode == BotMode::Record) {
                if (g_macro.size() > cp.macroSize) {
                    g_macro.resize(cp.macroSize);
                }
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

    void levelComplete() {
        if (g_safeMode) {
            this->resetLevel();
            return;
        }
        PlayLayer::levelComplete();
    }
};

class $modify(BotStats, GameStatsManager) {
    bool isItemUnlocked(UnlockType type, int key) {
        if (g_unlockIcons) return true;
        return GameStatsManager::isItemUnlocked(type, key);
    }
};

class $modify(BotMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto spr = createWhiteCircleBlackSquareSprite();
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(BotMenuLayer::onOpenMenu));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, 24.f});
        menu->setZOrder(9999);
        this->addChild(menu);

        return true;
    }

    void onOpenMenu(CCObject*) {
        toggleMiniBotPopup();
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto spr = createWhiteCircleBlackSquareSprite();
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(BotPauseLayer::onOpenMenu));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, win.height - 24.f});
        menu->setZOrder(9999);
        this->addChild(menu);
    }

    void onOpenMenu(CCObject*) {
        toggleMiniBotPopup();
    }
};
