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
#include <string>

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

// Core Bot & Physics State
static BotMode g_mode = BotMode::Disabled;
static int g_currentFrame = 0;
static size_t g_playbackIndex = 0;
static int g_activeSlot = 1;
static double g_speed = 1.0;

// Toggles (Eclipse / MegaHack Feature Set)
static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_autoSave = false;

static bool g_frameStepActive = false;
static bool g_frameStepPending = false;
static bool g_lockPhysicsDelta = false;

static bool g_noclip = false;
static bool g_noSpikes = false;
static bool g_jumpHack = false;
static bool g_freezePlayer = false;
static bool g_safeMode = false;
static bool g_noDeathDelay = false;

static bool g_layoutMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_hideTrail = false;
static bool g_hideAttempts = false;
static bool g_hideCheckpoints = false;
static bool g_unlockIcons = false;

// HUD Toggles
static bool g_showHud = true;
static bool g_hudCps = true;
static bool g_hudAcc = true;
static bool g_hudTick = true;
static bool g_hudSpeed = false;

// Live Telemetry
static int g_noclipTotalTicks = 0;
static int g_noclipDeathTicks = 0;
static int g_noclipDeaths = 0;
static std::deque<double> g_clickTimestamps;
static double g_sessionClock = 0.0;

static std::vector<MacroInput> g_macro;
static std::vector<CheckpointData> g_checkpoints;

class MiniBotStudioPopup;
static MiniBotStudioPopup* g_activePopup = nullptr;

static asp::fs::Path getSlotPath(int slot) {
    auto dir = Mod::get()->getConfigDir();
    (void)geode::utils::file::createDirectoryAll(dir);
    char name[32];
    std::snprintf(name, sizeof(name), "slot_%d.mbot", slot);
    return dir / name;
}

static void saveMacroToSlot(int slot) {
    auto path = getSlotPath(slot);
    std::ofstream out(path.string());
    if (!out.is_open()) return;
    out << g_macro.size() << "\n";
    for (const auto& m : g_macro) {
        out << m.frame << " " << m.button << " " << (m.push ? 1 : 0) << " " << (m.player1 ? 1 : 0) << "\n";
    }
}

static void loadMacroFromSlot(int slot) {
    auto path = getSlotPath(slot);
    std::ifstream in(path.string());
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
    g_playbackIndex = 0;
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

// Crisp White Circle + Dead-Center Inverted Solid Black Square Trigger Button
static CCNode* createWhiteCircleBlackSquareTrigger() {
    auto container = CCNode::create();
    container->setContentSize({38.f, 38.f});
    container->ignoreAnchorPointForPosition(false);
    container->setAnchorPoint({0.5f, 0.5f});

    // Outer white circle using GD's built-in circle sprite tinted pure white
    auto outerCircle = CCSprite::createWithSpriteFrameName("d_circle_01_001.png");
    if (!outerCircle) {
        outerCircle = CCSprite::createWithSpriteFrameName("GJ_button_04.png");
    }
    if (outerCircle) {
        outerCircle->setColor(ccc3(255, 255, 255));
        float maxSide = std::max(outerCircle->getContentSize().width, outerCircle->getContentSize().height);
        if (maxSide > 0.f) {
            outerCircle->setScale(36.f / maxSide);
        }
        outerCircle->setPosition({19.f, 19.f});
        container->addChild(outerCircle, 1);
    }

    // Inner inverted solid black square using properly anchored CCScale9Sprite
    auto innerSquare = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
    if (innerSquare) {
        innerSquare->setColor(ccc3(14, 14, 14));
        innerSquare->setContentSize({15.f, 15.f});
        innerSquare->setPosition({19.f, 19.f});
        container->addChild(innerSquare, 2);
    }

    return container;
}

// Sleek Sidebar Studio Menu (MegaHack / Eclipse Style)
class MiniBotStudioPopup : public geode::Popup {
protected:
    CCLayer* m_sidebarLayer = nullptr;
    CCLayer* m_contentLayer = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    int m_selectedTab = 0;

    bool init() override {
        if (!Popup::init(460.f, 275.f)) return false;

        this->setTitle("MINIBOT STUDIO");
        if (m_bgSprite) {
            m_bgSprite->setColor(ccc3(244, 244, 246));
        }
        if (m_title) {
            m_title->setColor(ccc3(16, 16, 20));
            m_title->setScale(0.62f);
        }

        auto sz = m_mainLayer->getContentSize();

        // Sidebar background card (left column)
        auto sideBg = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
        sideBg->setColor(ccc3(226, 226, 232));
        sideBg->setContentSize({116.f, sz.height - 62.f});
        sideBg->setPosition({68.f, sz.height / 2.f - 4.f});
        m_mainLayer->addChild(sideBg, 1);

        // Main content card (right panel)
        auto contentBg = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
        contentBg->setColor(ccc3(255, 255, 255));
        contentBg->setContentSize({314.f, sz.height - 62.f});
        contentBg->setPosition({292.f, sz.height / 2.f - 4.f});
        m_mainLayer->addChild(contentBg, 1);

        // Bottom live status strip
        auto footerBg = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
        footerBg->setColor(ccc3(20, 20, 24));
        footerBg->setContentSize({sz.width - 20.f, 20.f});
        footerBg->setPosition({sz.width / 2.f, 16.f});
        m_mainLayer->addChild(footerBg, 2);

        m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusLabel->setColor(ccc3(245, 245, 245));
        m_statusLabel->setScale(0.58f);
        m_statusLabel->setPosition({sz.width / 2.f, 16.f});
        m_mainLayer->addChild(m_statusLabel, 3);

        m_sidebarLayer = CCLayer::create();
        m_mainLayer->addChild(m_sidebarLayer, 4);

        m_contentLayer = CCLayer::create();
        m_mainLayer->addChild(m_contentLayer, 4);

        rebuildAll(0);
        this->scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        g_activePopup = nullptr;
        Popup::onClose(sender);
    }

    void buildSidebar() {
        m_sidebarLayer->removeAllChildren();
        auto sz = m_mainLayer->getContentSize();

        const char* tabs[6] = {
            "Bot & Replay",
            "Speed & Step",
            "Player",
            "Visuals",
            "HUD & Info",
            "Macro Slots"
        };

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_sidebarLayer->addChild(menu);

        float startY = sz.height - 54.f;
        float stepY = 32.f;

        for (int i = 0; i < 6; i++) {
            bool active = (m_selectedTab == i);
            auto pill = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
            pill->setColor(active ? ccc3(18, 18, 22) : ccc3(212, 212, 220));
            pill->setContentSize({104.f, 26.f});

            auto lbl = CCLabelBMFont::create(tabs[i], "bigFont.fnt");
            lbl->setColor(active ? ccc3(255, 255, 255) : ccc3(24, 24, 28));
            lbl->setScale(0.31f);
            lbl->setPosition({52.f, 13.f});
            pill->addChild(lbl);

            auto btn = CCMenuItemSpriteExtra::create(pill, this, menu_selector(MiniBotStudioPopup::onSelectTab));
            btn->setTag(i);
            btn->setPosition({68.f, startY - i * stepY});
            menu->addChild(btn);
        }
    }

    void addCleanToggle(CCMenu* menu, const char* title, bool enabled, CCPoint pos, SEL_MenuHandler cb) {
        float w = 144.f;
        float h = 28.f;

        auto card = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
        card->setColor(enabled ? ccc3(22, 22, 26) : ccc3(236, 236, 242));
        card->setContentSize({w, h});

        auto titleLbl = CCLabelBMFont::create(title, "bigFont.fnt");
        titleLbl->setColor(enabled ? ccc3(255, 255, 255) : ccc3(25, 25, 30));
        titleLbl->setScale(0.30f);
        titleLbl->setAnchorPoint({0.f, 0.5f});
        titleLbl->setPosition({8.f, h / 2.f});
        card->addChild(titleLbl);

        auto badge = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
        badge->setColor(enabled ? ccc3(255, 255, 255) : ccc3(185, 185, 195));
        badge->setContentSize({28.f, 16.f});
        badge->setPosition({w - 19.f, h / 2.f});
        card->addChild(badge);

        auto badgeLbl = CCLabelBMFont::create(enabled ? "ON" : "OFF", "bigFont.fnt");
        badgeLbl->setColor(enabled ? ccc3(16, 16, 20) : ccc3(60, 60, 68));
        badgeLbl->setScale(0.24f);
        badgeLbl->setPosition({14.f, 8.f});
        badge->addChild(badgeLbl);

        auto item = CCMenuItemSpriteExtra::create(card, this, cb);
        item->setPosition(pos);
        menu->addChild(item);
    }

    void addActionButton(CCMenu* menu, const char* title, CCPoint pos, SEL_MenuHandler cb, float w = 144.f, bool inverted = true) {
        float h = 28.f;
        auto card = cocos2d::extension::CCScale9Sprite::create("square02_small.png");
        card->setColor(inverted ? ccc3(20, 20, 24) : ccc3(228, 228, 235));
        card->setContentSize({w, h});

        auto lbl = CCLabelBMFont::create(title, "bigFont.fnt");
        lbl->setColor(inverted ? ccc3(255, 255, 255) : ccc3(20, 20, 24));
        lbl->setScale(0.31f);
        lbl->setPosition({w / 2.f, h / 2.f});
        card->addChild(lbl);

        auto item = CCMenuItemSpriteExtra::create(card, this, cb);
        item->setPosition(pos);
        menu->addChild(item);
    }

    void buildContent() {
        m_contentLayer->removeAllChildren();
        auto sz = m_mainLayer->getContentSize();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_contentLayer->addChild(menu);

        float colL = 216.f;
        float colR = 368.f;
        float r1 = sz.height - 56.f;
        float r2 = sz.height - 92.f;
        float r3 = sz.height - 128.f;
        float r4 = sz.height - 164.f;
        float r5 = sz.height - 200.f;

        if (m_selectedTab == 0) {
            const char* modeText = (g_mode == BotMode::Record) ? "State: RECORDING" :
                                   (g_mode == BotMode::Playback) ? "State: PLAYBACK" : "State: OFF";
            addActionButton(menu, modeText, {colL, r1}, menu_selector(MiniBotStudioPopup::onCycleMode));
            addActionButton(menu, "Clear Macro", {colR, r1}, menu_selector(MiniBotStudioPopup::onClearMacro), 144.f, false);

            addCleanToggle(menu, "Practice Fix", g_practiceFix, {colL, r2}, menu_selector(MiniBotStudioPopup::onTogglePracticeFix));
            addCleanToggle(menu, "Ignore Input", g_ignoreInput, {colR, r2}, menu_selector(MiniBotStudioPopup::onToggleIgnoreInput));

            addCleanToggle(menu, "Auto-Save Win", g_autoSave, {colL, r3}, menu_selector(MiniBotStudioPopup::onToggleAutoSave));
            addActionButton(menu, "Quick Save", {colR, r3}, menu_selector(MiniBotStudioPopup::onSaveCurrentSlot));

            addActionButton(menu, "Quick Load", {colL, r4}, menu_selector(MiniBotStudioPopup::onLoadCurrentSlot), 144.f, false);
            addActionButton(menu, "Reset Replay", {colR, r4}, menu_selector(MiniBotStudioPopup::onRewindPlayback), 144.f, false);

            auto note = CCLabelBMFont::create("Deterministic tick recorder with checkpoint rollback.", "chatFont.fnt");
            note->setColor(ccc3(95, 95, 105));
            note->setScale(0.58f);
            note->setPosition({292.f, r5});
            m_contentLayer->addChild(note);
        }
        else if (m_selectedTab == 1) {
            auto title = CCLabelBMFont::create("Custom Speed Multiplier", "bigFont.fnt");
            title->setColor(ccc3(20, 20, 25));
            title->setScale(0.36f);
            title->setPosition({292.f, r1 + 4.f});
            m_contentLayer->addChild(title);

            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.12g", g_speed);
            auto input = TextInput::create(196.f, "Type speed...", "chatFont.fnt");
            input->setString(buf);
            input->setCommonFilter(CommonFilter::Float);
            input->setPosition({242.f, r2});
            input->setCallback([](const std::string& str) {
                if (str.empty()) return;
                char* end = nullptr;
                double val = std::strtod(str.c_str(), &end);
                if (end != str.c_str() && std::isfinite(val)) {
                    g_speed = std::clamp(val, 0.0000000000000000001, 700000000.0);
                }
            });
            m_contentLayer->addChild(input);

            addActionButton(menu, "Reset 1.0x", {392.f, r2}, menu_selector(MiniBotStudioPopup::onResetSpeed), 94.f, false);

            addCleanToggle(menu, "Frame Stepper", g_frameStepActive, {colL, r3 - 6.f}, menu_selector(MiniBotStudioPopup::onToggleFrameStep));
            addActionButton(menu, "Step +1 Tick", {colR, r3 - 6.f}, menu_selector(MiniBotStudioPopup::onStepOneFrame));

            addCleanToggle(menu, "Lock 240Hz Step", g_lockPhysicsDelta, {colL, r4 - 6.f}, menu_selector(MiniBotStudioPopup::onToggleLockDelta));
        }
        else if (m_selectedTab == 2) {
            addCleanToggle(menu, "Noclip", g_noclip, {colL, r1}, menu_selector(MiniBotStudioPopup::onToggleNoclip));
            addCleanToggle(menu, "No Spikes", g_noSpikes, {colR, r1}, menu_selector(MiniBotStudioPopup::onToggleNoSpikes));

            addCleanToggle(menu, "Jump Hack", g_jumpHack, {colL, r2}, menu_selector(MiniBotStudioPopup::onToggleJumpHack));
            addCleanToggle(menu, "Freeze Player", g_freezePlayer, {colR, r2}, menu_selector(MiniBotStudioPopup::onToggleFreeze));

            addCleanToggle(menu, "Safe Mode", g_safeMode, {colL, r3}, menu_selector(MiniBotStudioPopup::onToggleSafeMode));
            addCleanToggle(menu, "No Death Delay", g_noDeathDelay, {colR, r3}, menu_selector(MiniBotStudioPopup::onToggleNoDeathDelay));

            addActionButton(menu, "Instant Complete", {colL, r4}, menu_selector(MiniBotStudioPopup::onInstantComplete));
            addActionButton(menu, "Reset Noclip Acc", {colR, r4}, menu_selector(MiniBotStudioPopup::onResetAcc), 144.f, false);
        }
        else if (m_selectedTab == 3) {
            addCleanToggle(menu, "Layout Mode", g_layoutMode, {colL, r1}, menu_selector(MiniBotStudioPopup::onToggleLayout));
            addCleanToggle(menu, "No Pulse", g_noPulse, {colR, r1}, menu_selector(MiniBotStudioPopup::onToggleNoPulse));

            addCleanToggle(menu, "No Glow", g_noGlow, {colL, r2}, menu_selector(MiniBotStudioPopup::onToggleNoGlow));
            addCleanToggle(menu, "Hide Trail", g_hideTrail, {colR, r2}, menu_selector(MiniBotStudioPopup::onToggleHideTrail));

            addCleanToggle(menu, "Hide Attempts", g_hideAttempts, {colL, r3}, menu_selector(MiniBotStudioPopup::onToggleHideAttempts));
            addCleanToggle(menu, "Hide Checkpoints", g_hideCheckpoints, {colR, r3}, menu_selector(MiniBotStudioPopup::onToggleHideCheckpoints));

            addCleanToggle(menu, "Unlock All Icons", g_unlockIcons, {colL, r4}, menu_selector(MiniBotStudioPopup::onToggleUnlockIcons));
        }
        else if (m_selectedTab == 4) {
            addCleanToggle(menu, "Show Top HUD", g_showHud, {colL, r1}, menu_selector(MiniBotStudioPopup::onToggleHud));
            addCleanToggle(menu, "HUD: CPS", g_hudCps, {colR, r1}, menu_selector(MiniBotStudioPopup::onToggleHudCps));

            addCleanToggle(menu, "HUD: Noclip Acc", g_hudAcc, {colL, r2}, menu_selector(MiniBotStudioPopup::onToggleHudAcc));
            addCleanToggle(menu, "HUD: Tick Count", g_hudTick, {colR, r2}, menu_selector(MiniBotStudioPopup::onToggleHudTick));

            addCleanToggle(menu, "HUD: Speed", g_hudSpeed, {colL, r3}, menu_selector(MiniBotStudioPopup::onToggleHudSpeed));
            addActionButton(menu, "Reset HUD Stats", {colR, r3}, menu_selector(MiniBotStudioPopup::onResetAcc), 144.f, false);
        }
        else if (m_selectedTab == 5) {
            char slotHeader[48];
            std::snprintf(slotHeader, sizeof(slotHeader), "Active Macro Slot: #%d", g_activeSlot);
            auto hdr = CCLabelBMFont::create(slotHeader, "bigFont.fnt");
            hdr->setColor(ccc3(20, 20, 25));
            hdr->setScale(0.36f);
            hdr->setPosition({292.f, r1 + 4.f});
            m_contentLayer->addChild(hdr);

            for (int s = 1; s <= 5; s++) {
                char sLbl[16];
                std::snprintf(sLbl, sizeof(sLbl), "Slot %d", s);
                float xPos = 166.f + (s - 1) * 63.f;
                addActionButton(menu, sLbl, {xPos, r2}, menu_selector(MiniBotStudioPopup::onPickSlot), 56.f, g_activeSlot == s);
                menu->getChildren()->lastObject()->setTag(s);
            }

            addActionButton(menu, "Save to Slot", {colL, r3 - 6.f}, menu_selector(MiniBotStudioPopup::onSaveCurrentSlot));
            addActionButton(menu, "Load from Slot", {colR, r3 - 6.f}, menu_selector(MiniBotStudioPopup::onLoadCurrentSlot), 144.f, false);
        }
    }

    void rebuildAll(int tab) {
        m_selectedTab = tab;
        buildSidebar();
        buildContent();
    }

    void update(float) override {
        if (!m_statusLabel) return;
        char buf[140];
        std::snprintf(
            buf, sizeof(buf),
            "Slot %d | Tick %d | Inputs %zu | CPS %d | Acc %.2f%% | %.6gx",
            g_activeSlot, g_currentFrame, g_macro.size(), getCurrentCPS(), getNoclipAccuracy(), g_speed
        );
        m_statusLabel->setString(buf);
    }

    void onSelectTab(CCObject* sender) { rebuildAll(sender->getTag()); }
    void onCycleMode(CCObject*) {
        if (g_mode == BotMode::Disabled) g_mode = BotMode::Record;
        else if (g_mode == BotMode::Record) g_mode = BotMode::Playback;
        else g_mode = BotMode::Disabled;
        buildContent();
    }
    void onClearMacro(CCObject*) {
        g_macro.clear();
        g_checkpoints.clear();
        g_currentFrame = 0;
        g_playbackIndex = 0;
        buildContent();
    }
    void onRewindPlayback(CCObject*) {
        g_currentFrame = 0;
        g_playbackIndex = 0;
        buildContent();
    }
    void onTogglePracticeFix(CCObject*) { g_practiceFix = !g_practiceFix; buildContent(); }
    void onToggleIgnoreInput(CCObject*) { g_ignoreInput = !g_ignoreInput; buildContent(); }
    void onToggleAutoSave(CCObject*) { g_autoSave = !g_autoSave; buildContent(); }
    void onPickSlot(CCObject* sender) { g_activeSlot = sender->getTag(); buildContent(); }
    void onSaveCurrentSlot(CCObject*) {
        saveMacroToSlot(g_activeSlot);
        char msg[64];
        std::snprintf(msg, sizeof(msg), "Saved %zu inputs to Slot %d!", g_macro.size(), g_activeSlot);
        FLAlertLayer::create("MiniBot Studio", msg, "OK")->show();
    }
    void onLoadCurrentSlot(CCObject*) {
        loadMacroFromSlot(g_activeSlot);
        buildContent();
        char msg[64];
        std::snprintf(msg, sizeof(msg), "Loaded %zu inputs from Slot %d!", g_macro.size(), g_activeSlot);
        FLAlertLayer::create("MiniBot Studio", msg, "OK")->show();
    }
    void onResetSpeed(CCObject*) { g_speed = 1.0; buildContent(); }
    void onToggleFrameStep(CCObject*) { g_frameStepActive = !g_frameStepActive; buildContent(); }
    void onToggleLockDelta(CCObject*) { g_lockPhysicsDelta = !g_lockPhysicsDelta; buildContent(); }
    void onStepOneFrame(CCObject*) {
        g_frameStepActive = true;
        g_frameStepPending = true;
        if (auto pl = PlayLayer::get()) {
            pl->resume();
        }
        this->onClose(nullptr);
    }
    void onToggleNoclip(CCObject*) { g_noclip = !g_noclip; buildContent(); }
    void onToggleNoSpikes(CCObject*) { g_noSpikes = !g_noSpikes; buildContent(); }
    void onToggleJumpHack(CCObject*) { g_jumpHack = !g_jumpHack; buildContent(); }
    void onToggleFreeze(CCObject*) { g_freezePlayer = !g_freezePlayer; buildContent(); }
    void onToggleSafeMode(CCObject*) { g_safeMode = !g_safeMode; buildContent(); }
    void onToggleNoDeathDelay(CCObject*) { g_noDeathDelay = !g_noDeathDelay; buildContent(); }
    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            this->onClose(nullptr);
            pl->playEndAnimationToPos({0.f, 0.f});
        }
    }
    void onResetAcc(CCObject*) {
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;
        g_noclipDeaths = 0;
        buildContent();
    }
    void onToggleLayout(CCObject*) { g_layoutMode = !g_layoutMode; buildContent(); }
    void onToggleNoPulse(CCObject*) { g_noPulse = !g_noPulse; buildContent(); }
    void onToggleNoGlow(CCObject*) { g_noGlow = !g_noGlow; buildContent(); }
    void onToggleHideTrail(CCObject*) { g_hideTrail = !g_hideTrail; buildContent(); }
    void onToggleHideAttempts(CCObject*) { g_hideAttempts = !g_hideAttempts; buildContent(); }
    void onToggleHideCheckpoints(CCObject*) { g_hideCheckpoints = !g_hideCheckpoints; buildContent(); }
    void onToggleUnlockIcons(CCObject*) { g_unlockIcons = !g_unlockIcons; buildContent(); }
    void onToggleHud(CCObject*) { g_showHud = !g_showHud; buildContent(); }
    void onToggleHudCps(CCObject*) { g_hudCps = !g_hudCps; buildContent(); }
    void onToggleHudAcc(CCObject*) { g_hudAcc = !g_hudAcc; buildContent(); }
    void onToggleHudTick(CCObject*) { g_hudTick = !g_hudTick; buildContent(); }
    void onToggleHudSpeed(CCObject*) { g_hudSpeed = !g_hudSpeed; buildContent(); }

public:
    static MiniBotStudioPopup* create() {
        auto ret = new MiniBotStudioPopup();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

static void toggleStudioPopup() {
    if (g_activePopup) {
        g_activePopup->removeFromParent();
        g_activePopup = nullptr;
    } else {
        auto pop = MiniBotStudioPopup::create();
        g_activePopup = pop;
        pop->show();
    }
}

class $modify(BotKeyboard, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        if (down && !repeat && key == KEY_Tab) {
            toggleStudioPopup();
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
        double stepDt = g_lockPhysicsDelta ? (1.0 / 240.0) : static_cast<double>(dt);
        double effectiveDt = stepDt * g_speed;
        if (effectiveDt > 0.25) effectiveDt = 0.25;
        CCScheduler::update(static_cast<float>(effectiveDt));
    }
};

class $modify(BotGameLayer, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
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

        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);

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

    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objs, int count, float dt) {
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

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;

        auto win = CCDirector::sharedDirector()->getWinSize();
        m_fields->m_hudLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_fields->m_hudLabel->setScale(0.62f);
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
                std::string hud;
                if (g_hudCps) {
                    char b[32];
                    std::snprintf(b, sizeof(b), "CPS: %d", getCurrentCPS());
                    hud += b;
                }
                if (g_hudAcc) {
                    if (!hud.empty()) hud += "  |  ";
                    char b[48];
                    std::snprintf(b, sizeof(b), "Acc: %.2f%%", getNoclipAccuracy());
                    hud += b;
                }
                if (g_hudTick) {
                    if (!hud.empty()) hud += "  |  ";
                    char b[32];
                    std::snprintf(b, sizeof(b), "Tick: %d", g_currentFrame);
                    hud += b;
                }
                if (g_hudSpeed) {
                    if (!hud.empty()) hud += "  |  ";
                    char b[32];
                    std::snprintf(b, sizeof(b), "%.4gx", g_speed);
                    hud += b;
                }
                m_fields->m_hudLabel->setString(hud.c_str());
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        m_fields->m_diedThisTick = true;
        g_noclipDeaths++;
        if (g_noclip) return;
        PlayLayer::destroyPlayer(player, obj);
        if (g_noDeathDelay) {
            this->resetLevel();
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_frameStepActive = false;
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;
        g_noclipDeaths = 0;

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

    void removeCheckpoint(bool first) {
        PlayLayer::removeCheckpoint(first);
        if (!g_checkpoints.empty()) {
            g_checkpoints.pop_back();
        }
    }

    void levelComplete() {
        if (g_autoSave && g_mode == BotMode::Record) {
            saveMacroToSlot(g_activeSlot);
        }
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
        auto sprite = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(BotMenuLayer::onOpenStudio));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, win.height - 28.f});
        menu->setZOrder(9999);
        this->addChild(menu);

        return true;
    }

    void onOpenStudio(CCObject*) {
        toggleStudioPopup();
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto sprite = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(BotPauseLayer::onOpenStudio));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, win.height - 28.f});
        menu->setZOrder(9999);
        this->addChild(menu);
    }

    void onOpenStudio(CCObject*) {
        toggleStudioPopup();
    }
};
