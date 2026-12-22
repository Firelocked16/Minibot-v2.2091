#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <vector>
#include <deque>
#include <string>
#include <fstream>
#include <sstream>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <algorithm>

using namespace geode::prelude;

struct BotAction {
    uint64_t frame = 0;
    int button = 1;
    bool push = false;
    bool player1 = true;
};

struct CheckpointSnapshot {
    uint64_t frame = 0;
    size_t macroCount = 0;
};

enum class BotState {
    Disabled,
    Record,
    Playback
};

// Core Bot & Replay State
static BotState g_botState = BotState::Disabled;
static uint64_t g_currentFrame = 0;
static size_t g_playbackIdx = 0;
static std::vector<BotAction> g_macro;
static std::vector<CheckpointSnapshot> g_checkpoints;
static std::string g_activeReplayName = "autosave.gdr2";
static asp::fs::Path g_selectedReplayPath;
static bool g_hasSelectedPath = false;

// Bot Settings
static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_autoSaveOnWin = true;
static bool g_stopOnDeath = false;
static bool g_dualClickSync = false;
static bool g_releaseOnReset = true;
static bool g_autoLoadLevelReplay = false;
static bool g_editorPlayback = true;

// Speed, Physics & Stepper
static double g_speed = 1.0;
static bool g_frameStepActive = false;
static bool g_frameStepPending = false;
static bool g_lock240Hz = false;
static bool g_customGravity = false;
static float g_gravityScale = 1.0f;
static bool g_noMirror = false;

// Player Hacks
static bool g_noclip = false;
static bool g_noSpikes = false;
static bool g_noSolids = false;
static bool g_jumpHack = false;
static bool g_freezePlayer = false;
static bool g_safeMode = false;
static bool g_noDeathEffect = false;
static bool g_instantRespawn = false;
static bool g_autoPractice = false;
static bool g_unlockAllIcons = false;

// Visual & Trail
static bool g_layoutMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_noWavePulse = false;
static bool g_solidWaveTrail = false;
static bool g_hideTrail = false;
static bool g_hideAttempts = false;
static float g_waveTrailSize = 1.0f;

// HUD & Metrics
static bool g_showHud = true;
static bool g_hudShowCPS = true;
static bool g_hudShowAcc = true;
static bool g_hudShowTick = true;
static bool g_hudShowSpeed = true;
static float g_hudScale = 0.58f;
static float g_hudOpacity = 0.90f;

static uint64_t g_noclipTotalTicks = 0;
static uint64_t g_noclipDeathTicks = 0;
static std::deque<double> g_clickHistory;
static double g_uptimeSeconds = 0.0;

// Eclipse GDR2 Replay Folder Path
static asp::fs::Path getEclipseReplayDir() {
    auto dir = Mod::get()->getConfigDir().parentPath() / "eclipse.eclipse-menu" / "replays";
    (void)geode::utils::file::createDirectoryAll(dir);
    return dir;
}

static asp::fs::Path getTargetGdr2Path() {
    if (g_hasSelectedPath && !g_selectedReplayPath.empty()) {
        return g_selectedReplayPath;
    }
    std::string fname = g_activeReplayName.empty() ? "autosave.gdr2" : g_activeReplayName;
    if (fname.size() < 5 || fname.substr(fname.size() - 5) != ".gdr2") {
        fname += ".gdr2";
    }
    return getEclipseReplayDir() / fname;
}

// Binary .gdr2 / GDR2-compatible container reader & writer
static bool writeGdr2File(const asp::fs::Path& path) {
    auto parent = path.parentPath();
    if (!parent.empty()) {
        (void)geode::utils::file::createDirectoryAll(parent);
    }
    std::ofstream out(path.string(), std::ios::binary);
    if (!out.is_open()) return false;

    const char magic[4] = {'G', 'D', 'R', '2'};
    uint32_t version = 2;
    float tps = 240.0f;
    uint64_t count = static_cast<uint64_t>(g_macro.size());

    out.write(magic, 4);
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    out.write(reinterpret_cast<const char*>(&tps), sizeof(tps));
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));

    for (const auto& act : g_macro) {
        uint8_t btn = static_cast<uint8_t>(act.button);
        uint8_t flags = (act.push ? 1 : 0) | (act.player1 ? 2 : 0);
        out.write(reinterpret_cast<const char*>(&act.frame), sizeof(act.frame));
        out.write(reinterpret_cast<const char*>(&btn), sizeof(btn));
        out.write(reinterpret_cast<const char*>(&flags), sizeof(flags));
    }
    return out.good();
}

static bool readGdr2File(const asp::fs::Path& path) {
    std::ifstream in(path.string(), std::ios::binary);
    if (!in.is_open()) return false;

    char magic[4] = {0};
    in.read(magic, 4);
    if (in.gcount() != 4) return false;

    if (magic[0] == 'G' && magic[1] == 'D' && magic[2] == 'R' && magic[3] == '2') {
        uint32_t version = 0;
        float tps = 240.0f;
        uint64_t count = 0;
        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&tps), sizeof(tps));
        in.read(reinterpret_cast<char*>(&count), sizeof(count));
        if (!in.good() || count > 5000000ULL) return false;

        std::vector<BotAction> loaded;
        loaded.reserve(static_cast<size_t>(count));
        for (uint64_t i = 0; i < count; i++) {
            uint64_t frame = 0;
            uint8_t btn = 1;
            uint8_t flags = 0;
            in.read(reinterpret_cast<char*>(&frame), sizeof(frame));
            in.read(reinterpret_cast<char*>(&btn), sizeof(btn));
            in.read(reinterpret_cast<char*>(&flags), sizeof(flags));
            if (!in.good()) break;
            loaded.push_back({frame, static_cast<int>(btn), (flags & 1) != 0, (flags & 2) != 0});
        }
        g_macro = std::move(loaded);
        g_playbackIdx = 0;
        return true;
    }

    // Fallback plain-text macro parser
    in.clear();
    in.seekg(0);
    size_t textCount = 0;
    if (in >> textCount && textCount <= 5000000ULL) {
        std::vector<BotAction> loaded;
        loaded.reserve(textCount);
        for (size_t i = 0; i < textCount; i++) {
            uint64_t f = 0;
            int b = 1, p = 0, p1 = 1;
            if (in >> f >> b >> p >> p1) {
                loaded.push_back({f, b, p != 0, p1 != 0});
            }
        }
        if (!loaded.empty()) {
            g_macro = std::move(loaded);
            g_playbackIdx = 0;
            return true;
        }
    }
    return false;
}

static double calcNoclipAccuracy() {
    if (g_noclipTotalTicks == 0) return 100.0;
    uint64_t alive = (g_noclipTotalTicks > g_noclipDeathTicks) ? (g_noclipTotalTicks - g_noclipDeathTicks) : 0;
    return (static_cast<double>(alive) / static_cast<double>(g_noclipTotalTicks)) * 100.0;
}

static int calcCurrentCPS() {
    while (!g_clickHistory.empty() && (g_uptimeSeconds - g_clickHistory.front()) > 1.0) {
        g_clickHistory.pop_front();
    }
    return static_cast<int>(g_clickHistory.size());
}

// Solid White Circle + Centered Inverted Black Square Trigger
static CCNode* createWhiteCircleBlackSquareTrigger() {
    auto wrapper = CCNode::create();
    wrapper->ignoreAnchorPointForPosition(false);
    wrapper->setAnchorPoint({0.5f, 0.5f});
    wrapper->setContentSize({38.f, 38.f});

    // Solid filled white circle polygon via CCDrawNode (not a hollow ring)
    auto circleDraw = CCDrawNode::create();
    circleDraw->setPosition({19.f, 19.f});
    const int segments = 48;
    const float radius = 17.5f;
    CCPoint pts[segments];
    for (int i = 0; i < segments; i++) {
        float theta = (2.0f * 3.14159265f * static_cast<float>(i)) / static_cast<float>(segments);
        pts[i] = CCPoint{std::cos(theta) * radius, std::sin(theta) * radius};
    }
    circleDraw->drawPolygon(pts, segments, ccc4f(1.f, 1.f, 1.f, 1.f), 1.5f, ccc4f(0.10f, 0.10f, 0.10f, 1.f));
    wrapper->addChild(circleDraw, 1);

    // Centered inverted solid black square using CCScale9Sprite
    auto innerSquare = CCScale9Sprite::create("square02_small.png");
    if (innerSquare) {
        innerSquare->setColor(ccc3(12, 12, 12));
        innerSquare->setOpacity(255);
        innerSquare->setContentSize({13.f, 13.f});
        innerSquare->setPosition({19.f, 19.f});
        wrapper->addChild(innerSquare, 2);
    }

    return wrapper;
}

class MiniBotStudioPopup;
static MiniBotStudioPopup* g_openStudio = nullptr;

class MiniBotStudioPopup : public geode::Popup {
protected:
    CCLayer* m_sidebarLayer = nullptr;
    CCLayer* m_contentLayer = nullptr;
    CCLabelBMFont* m_statusFooter = nullptr;
    int m_activeCategory = 0;

    bool init() {
        if (!Popup::init(450.f, 275.f, "GJ_square01.png")) return false;

        this->setTitle("MINIBOT STUDIO");
        if (m_bgSprite) {
            m_bgSprite->setColor(ccc3(244, 244, 244));
        }
        if (m_title) {
            m_title->setColor(ccc3(15, 15, 15));
            m_title->setScale(0.62f);
        }

        auto sz = m_mainLayer->getContentSize();

        auto divider = CCScale9Sprite::create("square02_small.png");
        if (divider) {
            divider->setColor(ccc3(205, 205, 205));
            divider->setContentSize({2.f, sz.height - 56.f});
            divider->setPosition({114.f, sz.height / 2.f - 4.f});
            m_mainLayer->addChild(divider);
        }

        m_sidebarLayer = CCLayer::create();
        m_mainLayer->addChild(m_sidebarLayer);

        m_contentLayer = CCLayer::create();
        m_mainLayer->addChild(m_contentLayer);

        auto footerBg = CCScale9Sprite::create("square02_small.png");
        if (footerBg) {
            footerBg->setColor(ccc3(22, 22, 22));
            footerBg->setContentSize({sz.width - 20.f, 20.f});
            footerBg->setPosition({sz.width / 2.f, 15.f});
            m_mainLayer->addChild(footerBg);
        }

        m_statusFooter = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusFooter->setColor(ccc3(255, 255, 255));
        m_statusFooter->setScale(0.58f);
        m_statusFooter->setPosition({sz.width / 2.f, 15.f});
        m_mainLayer->addChild(m_statusFooter);

        rebuildSidebar();
        rebuildCategory(0);
        this->scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        g_openStudio = nullptr;
        Popup::onClose(sender);
    }

    void rebuildSidebar() {
        m_sidebarLayer->removeAllChildren();
        auto sz = m_mainLayer->getContentSize();
        const char* cats[6] = {
            "Bot & Replay",
            "GDR2 Picker",
            "Speed & Step",
            "Player Hacks",
            "Visual & Trail",
            "HUD & System"
        };

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_sidebarLayer->addChild(menu);

        float startY = sz.height - 52.f;
        for (int i = 0; i < 6; i++) {
            bool selected = (m_activeCategory == i);
            auto card = CCScale9Sprite::create("square02_small.png");
            card->setColor(selected ? ccc3(18, 18, 18) : ccc3(224, 224, 224));
            card->setContentSize({94.f, 26.f});

            auto lbl = CCLabelBMFont::create(cats[i], "bigFont.fnt");
            lbl->setColor(selected ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
            lbl->setScale(0.30f);
            lbl->setPosition({47.f, 13.f});
            card->addChild(lbl);

            auto btn = CCMenuItemSpriteExtra::create(card, this, menu_selector(MiniBotStudioPopup::onSelectCategory));
            btn->setTag(i);
            btn->setPosition({60.f, startY - i * 31.f});
            menu->addChild(btn);
        }
    }

    void addToggleCard(CCMenu* menu, const char* label, bool enabled, CCPoint pos, SEL_MenuHandler cb) {
        float w = 152.f;
        float h = 24.f;
        auto card = CCScale9Sprite::create("square02_small.png");
        card->setColor(enabled ? ccc3(20, 20, 20) : ccc3(226, 226, 226));
        card->setContentSize({w, h});

        auto nameLbl = CCLabelBMFont::create(label, "bigFont.fnt");
        nameLbl->setColor(enabled ? ccc3(255, 255, 255) : ccc3(22, 22, 22));
        nameLbl->setScale(0.29f);
        nameLbl->setAnchorPoint({0.f, 0.5f});
        nameLbl->setPosition({8.f, h / 2.f});
        card->addChild(nameLbl);

        auto pill = CCLabelBMFont::create(enabled ? "ON" : "OFF", "bigFont.fnt");
        pill->setColor(enabled ? ccc3(120, 255, 140) : ccc3(110, 110, 110));
        pill->setScale(0.28f);
        pill->setAnchorPoint({1.f, 0.5f});
        pill->setPosition({w - 8.f, h / 2.f});
        card->addChild(pill);

        auto item = CCMenuItemSpriteExtra::create(card, this, cb);
        item->setPosition(pos);
        menu->addChild(item);
    }

    void addButtonCard(CCMenu* menu, const char* title, CCPoint pos, SEL_MenuHandler cb, float w = 152.f) {
        float h = 24.f;
        auto card = CCScale9Sprite::create("square02_small.png");
        card->setColor(ccc3(26, 26, 26));
        card->setContentSize({w, h});

        auto lbl = CCLabelBMFont::create(title, "bigFont.fnt");
        lbl->setColor(ccc3(255, 255, 255));
        lbl->setScale(0.30f);
        lbl->setPosition({w / 2.f, h / 2.f});
        card->addChild(lbl);

        auto item = CCMenuItemSpriteExtra::create(card, this, cb);
        item->setPosition(pos);
        menu->addChild(item);
    }

    void addSliderRow(CCLayer* parent, const char* title, float value, float minVal, float maxVal, CCPoint pos, SEL_MenuHandler onSlide) {
        auto lbl = CCLabelBMFont::create(title, "bigFont.fnt");
        lbl->setColor(ccc3(20, 20, 20));
        lbl->setScale(0.30f);
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setPosition({pos.x - 150.f, pos.y + 11.f});
        parent->addChild(lbl);

        auto slider = Slider::create(this, onSlide, 0.72f);
        float norm = (maxVal > minVal) ? std::clamp((value - minVal) / (maxVal - minVal), 0.f, 1.f) : 0.f;
        slider->setValue(norm);
        slider->setPosition({pos.x + 15.f, pos.y - 3.f});
        parent->addChild(slider);
    }

    void rebuildCategory(int cat) {
        m_activeCategory = cat;
        m_contentLayer->removeAllChildren();

        auto sz = m_mainLayer->getContentSize();
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_contentLayer->addChild(menu);

        float col1 = 198.f;
        float col2 = 358.f;
        float r1 = sz.height - 52.f;
        float r2 = r1 - 30.f;
        float r3 = r2 - 30.f;
        float r4 = r3 - 30.f;
        float r5 = r4 - 30.f;
        float r6 = r5 - 30.f;

        if (cat == 0) {
            const char* modeText = (g_botState == BotState::Record) ? "Bot: RECORDING" :
                                   (g_botState == BotState::Playback) ? "Bot: PLAYBACK" : "Bot: DISABLED";
            addButtonCard(menu, modeText, {col1, r1}, menu_selector(MiniBotStudioPopup::onCycleBotState));
            addButtonCard(menu, "Clear Macro", {col2, r1}, menu_selector(MiniBotStudioPopup::onClearMacro));

            addToggleCard(menu, "Practice Fix", g_practiceFix, {col1, r2}, menu_selector(MiniBotStudioPopup::onTogglePracticeFix));
            addToggleCard(menu, "Ignore Input", g_ignoreInput, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleIgnoreInput));

            addToggleCard(menu, "Auto-Save Win", g_autoSaveOnWin, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleAutoSaveWin));
            addToggleCard(menu, "Stop On Death", g_stopOnDeath, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleStopOnDeath));

            addToggleCard(menu, "Dual Click Sync", g_dualClickSync, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleDualSync));
            addToggleCard(menu, "Release Reset", g_releaseOnReset, {col2, r4}, menu_selector(MiniBotStudioPopup::onToggleReleaseReset));

            addToggleCard(menu, "Editor Playback", g_editorPlayback, {col1, r5}, menu_selector(MiniBotStudioPopup::onToggleEditorPlay));
            addToggleCard(menu, "Auto-Load .gdr2", g_autoLoadLevelReplay, {col2, r5}, menu_selector(MiniBotStudioPopup::onToggleAutoLoad));

            addButtonCard(menu, "Quick Save .gdr2", {col1, r6}, menu_selector(MiniBotStudioPopup::onSaveGdr2));
            addButtonCard(menu, "Quick Load .gdr2", {col2, r6}, menu_selector(MiniBotStudioPopup::onLoadGdr2));
        }
        else if (cat == 1) {
            auto header = CCLabelBMFont::create("Eclipse GDR2 Replay Folder", "bigFont.fnt");
            header->setColor(ccc3(20, 20, 20));
            header->setScale(0.34f);
            header->setPosition({278.f, r1 + 2.f});
            m_contentLayer->addChild(header);

            std::string displayPath = g_hasSelectedPath ? g_selectedReplayPath.filename().string() : g_activeReplayName;
            auto activeLbl = CCLabelBMFont::create(("Active File: " + displayPath).c_str(), "chatFont.fnt");
            activeLbl->setColor(ccc3(30, 30, 30));
            activeLbl->setScale(0.68f);
            activeLbl->setPosition({278.f, r2 + 6.f});
            m_contentLayer->addChild(activeLbl);

            // Native iOS File Picker Button
            addButtonCard(menu, "Pick .gdr2 File (iOS)", {col1, r3}, menu_selector(MiniBotStudioPopup::onPickGdr2File));
            addButtonCard(menu, "Load Picked .gdr2", {col2, r3}, menu_selector(MiniBotStudioPopup::onLoadGdr2));

            auto nameInput = TextInput::create(190.f, "Filename (e.g. run.gdr2)", "chatFont.fnt");
            nameInput->setString(g_activeReplayName);
            nameInput->setPosition({220.f, r4});
            nameInput->setCallback([](const std::string& val) {
                if (!val.empty()) {
                    g_activeReplayName = val;
                    g_hasSelectedPath = false;
                }
            });
            m_contentLayer->addChild(nameInput);

            addButtonCard(menu, "Save As .gdr2", {376.f, r4}, menu_selector(MiniBotStudioPopup::onSaveGdr2), 114.f);

            addButtonCard(menu, "Use Eclipse Dir", {col1, r5}, menu_selector(MiniBotStudioPopup::onResetToEclipseDir));
            addButtonCard(menu, "Delete Selected", {col2, r5}, menu_selector(MiniBotStudioPopup::onDeleteSelectedGdr2));
        }
        else if (cat == 2) {
            auto speedLbl = CCLabelBMFont::create("Speed Multiplier", "bigFont.fnt");
            speedLbl->setColor(ccc3(20, 20, 20));
            speedLbl->setScale(0.35f);
            speedLbl->setPosition({278.f, r1 + 2.f});
            m_contentLayer->addChild(speedLbl);

            char speedBuf[64];
            std::snprintf(speedBuf, sizeof(speedBuf), "%.15g", g_speed);
            auto speedInput = TextInput::create(205.f, "Type speed...", "chatFont.fnt");
            speedInput->setString(speedBuf);
            speedInput->setCommonFilter(CommonFilter::Float);
            speedInput->setPosition({226.f, r2});
            speedInput->setCallback([](const std::string& s) {
                if (s.empty()) return;
                char* end = nullptr;
                double v = std::strtod(s.c_str(), &end);
                if (end != s.c_str() && std::isfinite(v)) {
                    g_speed = std::clamp(v, 0.0000000000000000001, 700000000.0);
                }
            });
            m_contentLayer->addChild(speedInput);

            addButtonCard(menu, "Reset 1.0x", {382.f, r2}, menu_selector(MiniBotStudioPopup::onResetSpeed), 102.f);

            addToggleCard(menu, "Frame Stepper", g_frameStepActive, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleFrameStep));
            addButtonCard(menu, "Step +1 Tick", {col2, r3}, menu_selector(MiniBotStudioPopup::onStepOneTick));

            addToggleCard(menu, "Lock 240Hz Step", g_lock240Hz, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleLock240));
            addToggleCard(menu, "Custom Gravity", g_customGravity, {col2, r4}, menu_selector(MiniBotStudioPopup::onToggleCustomGravity));

            char gravTitle[48];
            std::snprintf(gravTitle, sizeof(gravTitle), "Gravity Scale: %.2fx", g_gravityScale);
            addSliderRow(m_contentLayer, gravTitle, g_gravityScale, 0.1f, 3.0f, {278.f, r5 - 4.f}, menu_selector(MiniBotStudioPopup::onGravitySlider));

            addToggleCard(menu, "No Mirror Portal", g_noMirror, {col1, r6}, menu_selector(MiniBotStudioPopup::onToggleNoMirror));
            addButtonCard(menu, "Reset Physics", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetPhysics));
        }
        else if (cat == 3) {
            addToggleCard(menu, "Noclip", g_noclip, {col1, r1}, menu_selector(MiniBotStudioPopup::onToggleNoclip));
            addToggleCard(menu, "No Spikes", g_noSpikes, {col2, r1}, menu_selector(MiniBotStudioPopup::onToggleNoSpikes));

            addToggleCard(menu, "No Solids", g_noSolids, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleNoSolids));
            addToggleCard(menu, "Jump Hack", g_jumpHack, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleJumpHack));

            addToggleCard(menu, "Freeze Player", g_freezePlayer, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleFreeze));
            addToggleCard(menu, "Safe Mode", g_safeMode, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleSafeMode));

            addToggleCard(menu, "No Death FX", g_noDeathEffect, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleNoDeathFX));
            addToggleCard(menu, "Instant Respawn", g_instantRespawn, {col2, r4}, menu_selector(MiniBotStudioPopup::onToggleInstantRespawn));

            addToggleCard(menu, "Auto Practice", g_autoPractice, {col1, r5}, menu_selector(MiniBotStudioPopup::onToggleAutoPractice));
            addToggleCard(menu, "Unlock Icons", g_unlockAllIcons, {col2, r5}, menu_selector(MiniBotStudioPopup::onToggleUnlockIcons));

            addButtonCard(menu, "Instant Complete", {col1, r6}, menu_selector(MiniBotStudioPopup::onInstantComplete));
            addButtonCard(menu, "Reset Noclip Acc", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetNoclipAcc));
        }
        else if (cat == 4) {
            addToggleCard(menu, "Layout Mode", g_layoutMode, {col1, r1}, menu_selector(MiniBotStudioPopup::onToggleLayout));
            addToggleCard(menu, "No Pulse", g_noPulse, {col2, r1}, menu_selector(MiniBotStudioPopup::onToggleNoPulse));

            addToggleCard(menu, "No Glow", g_noGlow, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleNoGlow));
            addToggleCard(menu, "No Wave Pulse", g_noWavePulse, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleNoWavePulse));

            addToggleCard(menu, "Solid Wave Trail", g_solidWaveTrail, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleSolidWave));
            addToggleCard(menu, "Hide Player Trail", g_hideTrail, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleHideTrail));

            addToggleCard(menu, "Hide Attempts", g_hideAttempts, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleHideAttempts));
            addButtonCard(menu, "Reset Visuals", {col2, r4}, menu_selector(MiniBotStudioPopup::onResetVisuals));

            char waveTitle[48];
            std::snprintf(waveTitle, sizeof(waveTitle), "Wave Trail Size: %.2fx", g_waveTrailSize);
            addSliderRow(m_contentLayer, waveTitle, g_waveTrailSize, 0.1f, 4.0f, {278.f, r5 - 6.f}, menu_selector(MiniBotStudioPopup::onWaveTrailSlider));
        }
        else if (cat == 5) {
            addToggleCard(menu, "Enable Top HUD", g_showHud, {col1, r1}, menu_selector(MiniBotStudioPopup::onToggleShowHud));
            addToggleCard(menu, "Show CPS", g_hudShowCPS, {col2, r1}, menu_selector(MiniBotStudioPopup::onToggleHudCPS));

            addToggleCard(menu, "Show Noclip Acc", g_hudShowAcc, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleHudAcc));
            addToggleCard(menu, "Show Tick/Frame", g_hudShowTick, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleHudTick));

            addToggleCard(menu, "Show Speed", g_hudShowSpeed, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleHudSpeed));
            addButtonCard(menu, "Reset HUD Defaults", {col2, r3}, menu_selector(MiniBotStudioPopup::onResetHud));

            char scaleTitle[48];
            std::snprintf(scaleTitle, sizeof(scaleTitle), "HUD Scale: %.2f", g_hudScale);
            addSliderRow(m_contentLayer, scaleTitle, g_hudScale, 0.30f, 1.20f, {278.f, r4 - 4.f}, menu_selector(MiniBotStudioPopup::onHudScaleSlider));

            char opTitle[48];
            std::snprintf(opTitle, sizeof(opTitle), "HUD Opacity: %d%%", static_cast<int>(g_hudOpacity * 100.f));
            addSliderRow(m_contentLayer, opTitle, g_hudOpacity, 0.10f, 1.0f, {278.f, r5 - 12.f}, menu_selector(MiniBotStudioPopup::onHudOpacitySlider));
        }
    }

    void update(float) override {
        if (!m_statusFooter) return;
        char buf[160];
        std::snprintf(
            buf, sizeof(buf),
            "Tick: %llu | Actions: %zu | CPS: %d | Acc: %.2f%% | Speed: %.6gx",
            static_cast<unsigned long long>(g_currentFrame),
            g_macro.size(),
            calcCurrentCPS(),
            calcNoclipAccuracy(),
            g_speed
        );
        m_statusFooter->setString(buf);
    }

    void onSelectCategory(CCObject* sender) {
        m_activeCategory = sender->getTag();
        rebuildSidebar();
        rebuildCategory(m_activeCategory);
    }

    // Category 0 Callbacks
    void onCycleBotState(CCObject*) {
        if (g_botState == BotState::Disabled) g_botState = BotState::Record;
        else if (g_botState == BotState::Record) g_botState = BotState::Playback;
        else g_botState = BotState::Disabled;
        rebuildCategory(0);
    }
    void onClearMacro(CCObject*) {
        g_macro.clear();
        g_checkpoints.clear();
        g_currentFrame = 0;
        g_playbackIdx = 0;
        rebuildCategory(0);
    }
    void onTogglePracticeFix(CCObject*) { g_practiceFix = !g_practiceFix; rebuildCategory(0); }
    void onToggleIgnoreInput(CCObject*) { g_ignoreInput = !g_ignoreInput; rebuildCategory(0); }
    void onToggleAutoSaveWin(CCObject*) { g_autoSaveOnWin = !g_autoSaveOnWin; rebuildCategory(0); }
    void onToggleStopOnDeath(CCObject*) { g_stopOnDeath = !g_stopOnDeath; rebuildCategory(0); }
    void onToggleDualSync(CCObject*) { g_dualClickSync = !g_dualClickSync; rebuildCategory(0); }
    void onToggleReleaseReset(CCObject*) { g_releaseOnReset = !g_releaseOnReset; rebuildCategory(0); }
    void onToggleEditorPlay(CCObject*) { g_editorPlayback = !g_editorPlayback; rebuildCategory(0); }
    void onToggleAutoLoad(CCObject*) { g_autoLoadLevelReplay = !g_autoLoadLevelReplay; rebuildCategory(0); }

    void onSaveGdr2(CCObject*) {
        auto p = getTargetGdr2Path();
        if (writeGdr2File(p)) {
            FLAlertLayer::create("MiniBot GDR2", ("Saved to:\n" + p.filename().string()).c_str(), "OK")->show();
        } else {
            FLAlertLayer::create("MiniBot GDR2", "Failed to write .gdr2 file.", "OK")->show();
        }
    }

    void onLoadGdr2(CCObject*) {
        auto p = getTargetGdr2Path();
        if (readGdr2File(p)) {
            rebuildCategory(m_activeCategory);
            FLAlertLayer::create("MiniBot GDR2", ("Loaded " + std::to_string(g_macro.size()) + " actions!").c_str(), "OK")->show();
        } else {
            FLAlertLayer::create("MiniBot GDR2", "Could not read .gdr2 file.", "OK")->show();
        }
    }

    // Category 1 (Native iOS File Picker)
    void onPickGdr2File(CCObject*) {
        geode::utils::file::FilePickOptions opts;
        opts.defaultPath = getEclipseReplayDir();
        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "GD Replay Files (*.gdr2)";
        filter.files = {"*.gdr2", "*.gdr", "*.mbot"};
        opts.filters.push_back(filter);

        async::runtime().spawn(
            geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, opts),
            [](Result<std::optional<asp::fs::Path>> res) {
                if (res.isOk()) {
                    auto optPath = res.unwrap();
                    if (optPath.has_value()) {
                        g_selectedReplayPath = optPath.value();
                        g_hasSelectedPath = true;
                        g_activeReplayName = g_selectedReplayPath.filename().string();
                        if (readGdr2File(g_selectedReplayPath)) {
                            if (g_openStudio) {
                                g_openStudio->rebuildCategory(1);
                            }
                            FLAlertLayer::create(
                                "MiniBot GDR2",
                                ("Loaded " + g_activeReplayName + " (" + std::to_string(g_macro.size()) + " inputs)").c_str(),
                                "OK"
                            )->show();
                        }
                    }
                }
            }
        );
    }

    void onResetToEclipseDir(CCObject*) {
        g_hasSelectedPath = false;
        g_activeReplayName = "autosave.gdr2";
        rebuildCategory(1);
    }

    void onDeleteSelectedGdr2(CCObject*) {
        auto p = getTargetGdr2Path();
        if (geode::utils::file::removeFile(p).isOk()) {
            g_hasSelectedPath = false;
            rebuildCategory(1);
            FLAlertLayer::create("MiniBot GDR2", "Deleted replay file.", "OK")->show();
        }
    }

    // Category 2 Callbacks
    void onResetSpeed(CCObject*) { g_speed = 1.0; rebuildCategory(2); }
    void onToggleFrameStep(CCObject*) { g_frameStepActive = !g_frameStepActive; rebuildCategory(2); }
    void onStepOneTick(CCObject*) {
        g_frameStepActive = true;
        g_frameStepPending = true;
        if (auto pl = PlayLayer::get()) {
            pl->resume();
        }
        this->onClose(nullptr);
    }
    void onToggleLock240(CCObject*) { g_lock240Hz = !g_lock240Hz; rebuildCategory(2); }
    void onToggleCustomGravity(CCObject*) { g_customGravity = !g_customGravity; rebuildCategory(2); }
    void onGravitySlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_gravityScale = 0.1f + thumb->getValue() * 2.9f;
    }
    void onToggleNoMirror(CCObject*) { g_noMirror = !g_noMirror; rebuildCategory(2); }
    void onResetPhysics(CCObject*) {
        g_speed = 1.0;
        g_frameStepActive = false;
        g_lock240Hz = false;
        g_customGravity = false;
        g_gravityScale = 1.0f;
        g_noMirror = false;
        rebuildCategory(2);
    }

    // Category 3 Callbacks
    void onToggleNoclip(CCObject*) { g_noclip = !g_noclip; rebuildCategory(3); }
    void onToggleNoSpikes(CCObject*) { g_noSpikes = !g_noSpikes; rebuildCategory(3); }
    void onToggleNoSolids(CCObject*) { g_noSolids = !g_noSolids; rebuildCategory(3); }
    void onToggleJumpHack(CCObject*) { g_jumpHack = !g_jumpHack; rebuildCategory(3); }
    void onToggleFreeze(CCObject*) { g_freezePlayer = !g_freezePlayer; rebuildCategory(3); }
    void onToggleSafeMode(CCObject*) { g_safeMode = !g_safeMode; rebuildCategory(3); }
    void onToggleNoDeathFX(CCObject*) { g_noDeathEffect = !g_noDeathEffect; rebuildCategory(3); }
    void onToggleInstantRespawn(CCObject*) { g_instantRespawn = !g_instantRespawn; rebuildCategory(3); }
    void onToggleAutoPractice(CCObject*) { g_autoPractice = !g_autoPractice; rebuildCategory(3); }
    void onToggleUnlockIcons(CCObject*) { g_unlockAllIcons = !g_unlockAllIcons; rebuildCategory(3); }
    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            this->onClose(nullptr);
            pl->playEndAnimationToPos({0.f, 0.f});
        }
    }
    void onResetNoclipAcc(CCObject*) {
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;
        rebuildCategory(3);
    }

    // Category 4 Callbacks
    void onToggleLayout(CCObject*) { g_layoutMode = !g_layoutMode; rebuildCategory(4); }
    void onToggleNoPulse(CCObject*) { g_noPulse = !g_noPulse; rebuildCategory(4); }
    void onToggleNoGlow(CCObject*) { g_noGlow = !g_noGlow; rebuildCategory(4); }
    void onToggleNoWavePulse(CCObject*) { g_noWavePulse = !g_noWavePulse; rebuildCategory(4); }
    void onToggleSolidWave(CCObject*) { g_solidWaveTrail = !g_solidWaveTrail; rebuildCategory(4); }
    void onToggleHideTrail(CCObject*) { g_hideTrail = !g_hideTrail; rebuildCategory(4); }
    void onToggleHideAttempts(CCObject*) { g_hideAttempts = !g_hideAttempts; rebuildCategory(4); }
    void onResetVisuals(CCObject*) {
        g_layoutMode = false;
        g_noPulse = false;
        g_noGlow = false;
        g_noWavePulse = false;
        g_solidWaveTrail = false;
        g_hideTrail = false;
        g_hideAttempts = false;
        g_waveTrailSize = 1.0f;
        rebuildCategory(4);
    }
    void onWaveTrailSlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_waveTrailSize = 0.1f + thumb->getValue() * 3.9f;
    }

    // Category 5 Callbacks
    void onToggleShowHud(CCObject*) { g_showHud = !g_showHud; rebuildCategory(5); }
    void onToggleHudCPS(CCObject*) { g_hudShowCPS = !g_hudShowCPS; rebuildCategory(5); }
    void onToggleHudAcc(CCObject*) { g_hudShowAcc = !g_hudShowAcc; rebuildCategory(5); }
    void onToggleHudTick(CCObject*) { g_hudShowTick = !g_hudShowTick; rebuildCategory(5); }
    void onToggleHudSpeed(CCObject*) { g_hudShowSpeed = !g_hudShowSpeed; rebuildCategory(5); }
    void onResetHud(CCObject*) {
        g_showHud = true;
        g_hudShowCPS = true;
        g_hudShowAcc = true;
        g_hudShowTick = true;
        g_hudShowSpeed = true;
        g_hudScale = 0.58f;
        g_hudOpacity = 0.90f;
        rebuildCategory(5);
    }
    void onHudScaleSlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_hudScale = 0.30f + thumb->getValue() * 0.90f;
    }
    void onHudOpacitySlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_hudOpacity = 0.10f + thumb->getValue() * 0.90f;
    }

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
    if (g_openStudio) {
        g_openStudio->removeFromParent();
        g_openStudio = nullptr;
    } else {
        auto pop = MiniBotStudioPopup::create();
        g_openStudio = pop;
        pop->show();
    }
}

class $modify(StudioKeyboard, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        if (down && !repeat && key == KEY_Tab) {
            toggleStudioPopup();
            return true;
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);
    }
};

class $modify(StudioScheduler, CCScheduler) {
    void update(float dt) {
        g_uptimeSeconds += static_cast<double>(dt);
        if (g_frameStepActive) {
            if (g_frameStepPending) {
                g_frameStepPending = false;
                CCScheduler::update(1.0f / 240.0f);
            }
            return;
        }
        double effectiveDt = g_lock240Hz ? (1.0 / 240.0) : (static_cast<double>(dt) * g_speed);
        if (effectiveDt > 0.25) effectiveDt = 0.25;
        CCScheduler::update(static_cast<float>(effectiveDt));
    }
};

class $modify(StudioGameLayer, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (g_freezePlayer && m_player1) {
            return;
        }

        if (g_botState == BotState::Playback) {
            while (g_playbackIdx < g_macro.size() && g_macro[g_playbackIdx].frame <= g_currentFrame) {
                const auto& act = g_macro[g_playbackIdx];
                GJBaseGameLayer::handleButton(act.push, act.button, act.player1);
                g_playbackIdx++;
            }
        }

        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);

        if (g_jumpHack && m_player1) {
            m_player1->m_isOnGround = true;
        }
        if (g_customGravity && m_player1) {
            m_player1->m_gravityMod = g_gravityScale;
        }

        if (g_botState != BotState::Disabled) {
            g_currentFrame++;
        }
    }

    void handleButton(bool push, int button, bool player1) {
        if (push) {
            g_clickHistory.push_back(g_uptimeSeconds);
        }
        if (g_botState == BotState::Playback && g_ignoreInput) {
            return;
        }
        if (g_botState == BotState::Record) {
            g_macro.push_back({g_currentFrame, button, push, player1});
            if (g_dualClickSync) {
                g_macro.push_back({g_currentFrame, button, push, !player1});
            }
        }
        GJBaseGameLayer::handleButton(push, button, player1);
        if (g_dualClickSync && g_botState != BotState::Playback) {
            GJBaseGameLayer::handleButton(push, button, !player1);
        }
    }

    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objs, int count, float dt) {
        if ((g_noSpikes || g_noSolids) && objs) {
            for (int i = 0; i < count; i++) {
                auto obj = (*objs)[i];
                if (!obj) continue;
                if (g_noSpikes && obj->m_objectType == GameObjectType::Hazard) {
                    return;
                }
                if (g_noSolids && obj->m_objectType == GameObjectType::Solid) {
                    return;
                }
            }
        }
        GJBaseGameLayer::collisionCheckObjects(player, objs, count, dt);
    }
};

class $modify(StudioPlayLayer, PlayLayer) {
    struct Fields {
        CCLabelBMFont* m_topHud = nullptr;
        bool m_tickDied = false;
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;

        if (g_autoLoadLevelReplay && level) {
            std::string safeName = std::string(level->m_levelName) + ".gdr2";
            auto autoPath = getEclipseReplayDir() / safeName;
            if (readGdr2File(autoPath)) {
                g_activeReplayName = safeName;
                g_selectedReplayPath = autoPath;
                g_hasSelectedPath = true;
            }
        }

        auto win = CCDirector::sharedDirector()->getWinSize();
        m_fields->m_topHud = CCLabelBMFont::create("", "chatFont.fnt");
        m_fields->m_topHud->setAnchorPoint({0.f, 1.f});
        m_fields->m_topHud->setPosition({10.f, win.height - 8.f});
        m_fields->m_topHud->setZOrder(500);
        this->addChild(m_fields->m_topHud);

        if (g_autoPractice && !m_isPracticeMode) {
            this->togglePracticeMode(true);
        }

        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        g_noclipTotalTicks++;
        if (m_fields->m_tickDied) {
            g_noclipDeathTicks++;
            m_fields->m_tickDied = false;
        }

        if (m_attemptLabel) {
            m_attemptLabel->setVisible(!g_hideAttempts);
        }

        if (m_player1 && m_player1->m_waveTrail) {
            m_player1->m_waveTrail->setScale(g_waveTrailSize);
            m_player1->m_waveTrail->setVisible(!g_hideTrail);
        }

        if (m_fields->m_topHud) {
            m_fields->m_topHud->setVisible(g_showHud);
            if (g_showHud) {
                m_fields->m_topHud->setScale(g_hudScale);
                m_fields->m_topHud->setOpacity(static_cast<GLubyte>(g_hudOpacity * 255.f));

                std::string hud;
                if (g_hudShowCPS) {
                    hud += "CPS: " + std::to_string(calcCurrentCPS()) + "  ";
                }
                if (g_hudShowAcc) {
                    char accBuf[32];
                    std::snprintf(accBuf, sizeof(accBuf), "Acc: %.2f%%  ", calcNoclipAccuracy());
                    hud += accBuf;
                }
                if (g_hudShowTick) {
                    hud += "Tick: " + std::to_string(g_currentFrame) + "  ";
                }
                if (g_hudShowSpeed) {
                    char spdBuf[32];
                    std::snprintf(spdBuf, sizeof(spdBuf), "%.4gx", g_speed);
                    hud += spdBuf;
                }
                m_fields->m_topHud->setString(hud.c_str());
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        m_fields->m_tickDied = true;
        if (g_noclip) return;
        if (g_stopOnDeath && g_botState == BotState::Record) {
            g_botState = BotState::Disabled;
        }
        PlayLayer::destroyPlayer(player, obj);
        if (g_instantRespawn) {
            this->resetLevel();
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_frameStepActive = false;
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;

        if (g_practiceFix && m_isPracticeMode && !g_checkpoints.empty()) {
            const auto& cp = g_checkpoints.back();
            g_currentFrame = cp.frame;
            if (g_botState == BotState::Record) {
                if (g_macro.size() > cp.macroCount) {
                    g_macro.resize(cp.macroCount);
                }
                if (g_releaseOnReset) {
                    g_macro.push_back({g_currentFrame, 1, false, true});
                    g_macro.push_back({g_currentFrame, 1, false, false});
                }
            } else if (g_botState == BotState::Playback) {
                g_playbackIdx = cp.macroCount;
            }
        } else {
            g_currentFrame = 0;
            g_playbackIdx = 0;
            g_checkpoints.clear();
            if (g_botState == BotState::Record) {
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
        if (g_autoSaveOnWin && !g_macro.empty()) {
            (void)writeGdr2File(getTargetGdr2Path());
        }
        if (g_safeMode) {
            this->resetLevel();
            return;
        }
        PlayLayer::levelComplete();
    }
};

class $modify(StudioStats, GameStatsManager) {
    bool isItemUnlocked(UnlockType type, int key) {
        if (g_unlockAllIcons) return true;
        return GameStatsManager::isItemUnlocked(type, key);
    }
};

class $modify(StudioMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto trigger = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(trigger, this, menu_selector(StudioMenuLayer::onOpenStudio));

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

class $modify(StudioPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto trigger = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(trigger, this, menu_selector(StudioPauseLayer::onOpenStudio));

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
