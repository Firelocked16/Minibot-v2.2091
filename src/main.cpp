#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Slider.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <vector>
#include <deque>
#include <string>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <algorithm>

using namespace geode::prelude;

struct MacroInput {
    int frame = 0;
    int button = 1;
    bool push = false;
    bool player1 = true;
};

struct CheckpointState {
    int frame = 0;
    size_t macroSize = 0;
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

// Bot & GDR2 Controls
static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_autoSaveWin = false;
static bool g_stopOnDeath = false;
static bool g_dualClickSync = false;
static bool g_releaseOnPause = true;
static bool g_editorPlayback = false;
static bool g_deterministicRng = true;
static bool g_autoLoadLevel = false;

// Speed & Physics Controls
static bool g_frameStepActive = false;
static bool g_frameStepPending = false;
static bool g_lock240Hz = true;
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
static bool g_unlockIcons = false;

// Visuals & Trail
static bool g_layoutMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_noWavePulse = false;
static bool g_solidWaveTrail = false;
static bool g_hideTrail = false;
static bool g_hideAttempts = false;
static float g_waveTrailSize = 1.0f;

// HUD & System
static bool g_showHud = true;
static bool g_hudShowCPS = true;
static bool g_hudShowAcc = true;
static bool g_hudShowFrame = true;
static bool g_hudShowSpeed = true;
static float g_hudScale = 0.62f;
static float g_hudOpacity = 1.0f;

static int g_noclipTotalTicks = 0;
static int g_noclipDeathTicks = 0;
static std::deque<double> g_clickTimestamps;
static double g_sessionClock = 0.0;

static std::vector<MacroInput> g_macro;
static std::vector<CheckpointState> g_checkpoints;
static std::string g_activeFileName = "replay.gdr2";
static std::string g_lastPickedPath = "";

class MiniBotStudioPopup;
static MiniBotStudioPopup* g_activePopup = nullptr;

// Eclipse replay directory path
static asp::fs::Path getEclipseReplayDir() {
    auto dir = Mod::get()->getConfigDir().parentPath() / "eclipse.eclipse-menu" / "replays";
    (void)geode::utils::file::createDirectoryAll(dir);
    return dir;
}

static asp::fs::Path ensureGdr2Ext(const std::string& rawName) {
    std::string clean = rawName.empty() ? "replay.gdr2" : rawName;
    if (clean.size() < 5 || clean.substr(clean.size() - 5) != ".gdr2") {
        clean += ".gdr2";
    }
    return getEclipseReplayDir() / clean;
}

// Binary .gdr2 compatible reader/writer
static bool writeGdr2File(const asp::fs::Path& path) {
    std::ofstream out(path.string(), std::ios::binary);
    if (!out.is_open()) return false;

    const char magic[4] = {'G', 'D', 'R', '2'};
    uint32_t version = 2;
    uint32_t tps = 240;
    uint32_t count = static_cast<uint32_t>(g_macro.size());

    out.write(magic, 4);
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    out.write(reinterpret_cast<const char*>(&tps), sizeof(tps));
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));

    for (const auto& m : g_macro) {
        int32_t f = static_cast<int32_t>(m.frame);
        uint8_t btn = static_cast<uint8_t>(m.button);
        uint8_t flags = (m.push ? 1 : 0) | (m.player1 ? 0 : 2);
        out.write(reinterpret_cast<const char*>(&f), sizeof(f));
        out.write(reinterpret_cast<const char*>(&btn), sizeof(btn));
        out.write(reinterpret_cast<const char*>(&flags), sizeof(flags));
    }
    return true;
}

static bool readGdr2File(const asp::fs::Path& path) {
    std::ifstream in(path.string(), std::ios::binary);
    if (!in.is_open()) return false;

    char magic[4] = {0};
    in.read(magic, 4);
    if (std::memcmp(magic, "GDR2", 4) != 0) {
        // Fallback plain-text parser if non-binary replay
        in.clear();
        in.seekg(0);
        size_t n = 0;
        if (!(in >> n)) return false;
        g_macro.clear();
        g_macro.reserve(n);
        for (size_t i = 0; i < n; i++) {
            int f, b, p, p1;
            if (in >> f >> b >> p >> p1) {
                g_macro.push_back({f, b, p != 0, p1 != 0});
            }
        }
        return true;
    }

    uint32_t version = 0;
    uint32_t tps = 240;
    uint32_t count = 0;
    in.read(reinterpret_cast<char*>(&version), sizeof(version));
    in.read(reinterpret_cast<char*>(&tps), sizeof(tps));
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    if (!in || count > 20000000) return false;

    g_macro.clear();
    g_macro.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        int32_t f = 0;
        uint8_t btn = 1;
        uint8_t flags = 0;
        in.read(reinterpret_cast<char*>(&f), sizeof(f));
        in.read(reinterpret_cast<char*>(&btn), sizeof(btn));
        in.read(reinterpret_cast<char*>(&flags), sizeof(flags));
        if (!in) break;
        bool push = (flags & 1) != 0;
        bool p1 = (flags & 2) == 0;
        g_macro.push_back({static_cast<int>(f), static_cast<int>(btn), push, p1});
    }
    return true;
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

// Solid Filled White Circle + Centered Inverted Black Inner Square Trigger
static CCNode* createWhiteCircleBlackSquareTrigger() {
    auto root = CCNode::create();
    root->setContentSize({36.f, 36.f});
    root->ignoreAnchorPointForPosition(false);
    root->setAnchorPoint({0.5f, 0.5f});

    // Solid filled white circle using CCDrawNode polygon
    auto draw = CCDrawNode::create();
    draw->setPosition({18.f, 18.f});
    const int segs = 48;
    const float r = 16.5f;
    CCPoint pts[segs];
    for (int i = 0; i < segs; i++) {
        float ang = (2.f * 3.14159265f * i) / segs;
        pts[i] = CCPoint{std::cos(ang) * r, std::sin(ang) * r};
    }
    draw->drawPolygon(pts, segs, ccc4f(1.f, 1.f, 1.f, 1.f), 1.2f, ccc4f(0.08f, 0.08f, 0.08f, 1.f));
    root->addChild(draw);

    // Centered solid inverted black square inside the white circle
    auto sq = CCScale9Sprite::create("square02_small.png");
    if (sq) {
        sq->setColor(ccc3(12, 12, 12));
        sq->setContentSize({12.f, 12.f});
        sq->setPosition({18.f, 18.f});
        root->addChild(sq);
    }

    return root;
}

class MiniBotStudioPopup : public geode::Popup {
protected:
    CCLayer* m_contentLayer = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    int m_activeTab = 0;

    bool init() {
        if (!Popup::init(460.f, 290.f)) return false;

        this->setTitle("MINIBOT STUDIO");
        if (m_bgSprite) {
            m_bgSprite->setColor(ccc3(245, 245, 245));
        }
        if (m_title) {
            m_title->setColor(ccc3(15, 15, 15));
        }

        auto sz = m_mainLayer->getContentSize();

        auto footerBg = CCScale9Sprite::create("square02_small.png");
        if (footerBg) {
            footerBg->setColor(ccc3(22, 22, 22));
            footerBg->setContentSize({sz.width - 20.f, 22.f});
            footerBg->setPosition({sz.width / 2.f, 16.f});
            m_mainLayer->addChild(footerBg);
        }

        m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_statusLabel->setColor(ccc3(255, 255, 255));
        m_statusLabel->setScale(0.6f);
        m_statusLabel->setPosition({sz.width / 2.f, 16.f});
        m_mainLayer->addChild(m_statusLabel);

        m_contentLayer = CCLayer::create();
        m_mainLayer->addChild(m_contentLayer);

        rebuildAll();
        this->scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        g_activePopup = nullptr;
        Popup::onClose(sender);
    }

    void rebuildAll() {
        m_contentLayer->removeAllChildren();
        auto sz = m_mainLayer->getContentSize();

        const char* tabs[6] = {
            "Bot & Replay",
            "GDR2 Picker",
            "Speed & Step",
            "Player Hacks",
            "Visual & Trail",
            "HUD & System"
        };

        auto sidebarMenu = CCMenu::create();
        sidebarMenu->setPosition({0.f, 0.f});
        m_contentLayer->addChild(sidebarMenu);

        float sideX = 64.f;
        float startY = sz.height - 54.f;
        for (int i = 0; i < 6; i++) {
            bool active = (m_activeTab == i);
            auto card = CCScale9Sprite::create("square02_small.png");
            card->setColor(active ? ccc3(18, 18, 18) : ccc3(215, 215, 215));
            card->setContentSize({104.f, 26.f});

            auto lbl = CCLabelBMFont::create(tabs[i], "bigFont.fnt");
            lbl->setColor(active ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
            lbl->setScale(0.28f);
            lbl->setPosition({52.f, 13.f});
            card->addChild(lbl);

            auto btn = CCMenuItemSpriteExtra::create(card, this, menu_selector(MiniBotStudioPopup::onSelectTab));
            btn->setTag(i);
            btn->setPosition({sideX, startY - i * 31.f});
            sidebarMenu->addChild(btn);
        }

        auto pageBg = CCScale9Sprite::create("square02_small.png");
        if (pageBg) {
            pageBg->setColor(ccc3(232, 232, 232));
            pageBg->setContentSize({322.f, 214.f});
            pageBg->setPosition({286.f, 140.f});
            m_contentLayer->addChild(pageBg);
        }

        auto pageMenu = CCMenu::create();
        pageMenu->setPosition({0.f, 0.f});
        m_contentLayer->addChild(pageMenu);

        float col1 = 206.f;
        float col2 = 366.f;
        float r1 = 228.f;
        float r2 = 196.f;
        float r3 = 164.f;
        float r4 = 132.f;
        float r5 = 100.f;
        float r6 = 68.f;

        if (m_activeTab == 0) {
            const char* modeName = (g_mode == BotMode::Record) ? "Mode: RECORD" :
                                   (g_mode == BotMode::Playback) ? "Mode: PLAYBACK" : "Mode: OFF";
            addChip(pageMenu, modeName, {col1, r1}, menu_selector(MiniBotStudioPopup::onCycleMode));
            addChip(pageMenu, "Clear Bot", {col2, r1}, menu_selector(MiniBotStudioPopup::onClearBot));

            addToggle(pageMenu, "Practice Fix", g_practiceFix, {col1, r2}, menu_selector(MiniBotStudioPopup::onTogglePracticeFix));
            addToggle(pageMenu, "Ignore Input", g_ignoreInput, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleIgnoreInput));

            addToggle(pageMenu, "Auto-Save Win", g_autoSaveWin, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleAutoSaveWin));
            addToggle(pageMenu, "Stop On Death", g_stopOnDeath, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleStopOnDeath));

            addToggle(pageMenu, "Dual Click Sync", g_dualClickSync, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleDualSync));
            addToggle(pageMenu, "Release On Pause", g_releaseOnPause, {col2, r4}, menu_selector(MiniBotStudioPopup::onToggleReleasePause));

            addToggle(pageMenu, "Editor Playback", g_editorPlayback, {col1, r5}, menu_selector(MiniBotStudioPopup::onToggleEditorPlay));
            addToggle(pageMenu, "Lock RNG Seed", g_deterministicRng, {col2, r5}, menu_selector(MiniBotStudioPopup::onToggleRng));

            addChip(pageMenu, "Quick Save .gdr2", {col1, r6}, menu_selector(MiniBotStudioPopup::onQuickSave));
            addChip(pageMenu, "Quick Load .gdr2", {col2, r6}, menu_selector(MiniBotStudioPopup::onQuickLoad));
        }
        else if (m_activeTab == 1) {
            // Native iOS File Picker Button (no coal-mining!)
            addChip(pageMenu, "Pick .gdr2 File (iOS)", {286.f, r1}, menu_selector(MiniBotStudioPopup::onPickGdr2File), 308.f);

            auto nameInput = TextInput::create(195.f, "File name...", "chatFont.fnt");
            nameInput->setString(g_activeFileName);
            nameInput->setPosition({228.f, r2});
            nameInput->setCallback([](const std::string& s) {
                if (!s.empty()) g_activeFileName = s;
            });
            m_contentLayer->addChild(nameInput);

            addChip(pageMenu, "Save As .gdr2", {386.f, r2}, menu_selector(MiniBotStudioPopup::onSaveNamedGdr2), 110.f);

            addChip(pageMenu, "Load Named .gdr2", {col1, r3}, menu_selector(MiniBotStudioPopup::onLoadNamedGdr2));
            addToggle(pageMenu, "Auto-Load Level", g_autoLoadLevel, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleAutoLoad));

            addChip(pageMenu, "Delete Named File", {col1, r4}, menu_selector(MiniBotStudioPopup::onDeleteNamedGdr2));
            addChip(pageMenu, "Reload Last Picked", {col2, r4}, menu_selector(MiniBotStudioPopup::onReloadPicked));

            std::string displayPath = g_lastPickedPath.empty()
                ? ("Folder: eclipse.eclipse-menu/replays/" + g_activeFileName)
                : ("Picked: " + g_lastPickedPath);
            if (displayPath.size() > 54) {
                displayPath = "..." + displayPath.substr(displayPath.size() - 51);
            }
            auto pathLbl = CCLabelBMFont::create(displayPath.c_str(), "chatFont.fnt");
            pathLbl->setColor(ccc3(30, 30, 30));
            pathLbl->setScale(0.55f);
            pathLbl->setPosition({286.f, r5});
            m_contentLayer->addChild(pathLbl);
        }
        else if (m_activeTab == 2) {
            char sBuf[64];
            std::snprintf(sBuf, sizeof(sBuf), "%.12g", g_speed);
            auto speedInput = TextInput::create(195.f, "Speed...", "chatFont.fnt");
            speedInput->setString(sBuf);
            speedInput->setCommonFilter(CommonFilter::Float);
            speedInput->setPosition({228.f, r1});
            speedInput->setCallback([](const std::string& s) {
                if (s.empty()) return;
                char* end = nullptr;
                double v = std::strtod(s.c_str(), &end);
                if (end != s.c_str() && std::isfinite(v)) {
                    g_speed = std::clamp(v, 0.0000000000000000001, 700000000.0);
                }
            });
            m_contentLayer->addChild(speedInput);

            addChip(pageMenu, "Reset 1.0x", {386.f, r1}, menu_selector(MiniBotStudioPopup::onResetSpeed), 110.f);

            addToggle(pageMenu, "Frame Stepper", g_frameStepActive, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleFrameStep));
            addChip(pageMenu, "Step +1 Physics Tick", {col2, r2}, menu_selector(MiniBotStudioPopup::onStepTick));

            addToggle(pageMenu, "Lock 240Hz Step", g_lock240Hz, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggle240Hz));
            addToggle(pageMenu, "No Mirror Portal", g_noMirror, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleNoMirror));

            addToggle(pageMenu, "Custom Gravity", g_customGravity, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleGravity));
            addChip(pageMenu, "Reset Physics", {col2, r4}, menu_selector(MiniBotStudioPopup::onResetPhysics));

            auto gravTitle = CCLabelBMFont::create("Gravity Scale", "bigFont.fnt");
            gravTitle->setColor(ccc3(20, 20, 20));
            gravTitle->setScale(0.3f);
            gravTitle->setPosition({182.f, r5});
            m_contentLayer->addChild(gravTitle);

            auto gravSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onGravSlider), 0.65f);
            gravSlider->setValue(std::clamp((g_gravityScale - 0.2f) / 2.8f, 0.f, 1.f));
            gravSlider->setPosition({332.f, r5});
            m_contentLayer->addChild(gravSlider);
        }
        else if (m_activeTab == 3) {
            addToggle(pageMenu, "Noclip", g_noclip, {col1, r1}, menu_selector(MiniBotStudioPopup::onToggleNoclip));
            addToggle(pageMenu, "No Spikes", g_noSpikes, {col2, r1}, menu_selector(MiniBotStudioPopup::onToggleNoSpikes));

            addToggle(pageMenu, "No Solids", g_noSolids, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleNoSolids));
            addToggle(pageMenu, "Jump Hack", g_jumpHack, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleJumpHack));

            addToggle(pageMenu, "Freeze Player", g_freezePlayer, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleFreeze));
            addToggle(pageMenu, "Safe Mode", g_safeMode, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleSafeMode));

            addToggle(pageMenu, "No Death FX", g_noDeathEffect, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleNoDeathFx));
            addToggle(pageMenu, "Instant Respawn", g_instantRespawn, {col2, r4}, menu_selector(MiniBotStudioPopup::onToggleInstantRespawn));

            addToggle(pageMenu, "Auto Practice", g_autoPractice, {col1, r5}, menu_selector(MiniBotStudioPopup::onToggleAutoPractice));
            addToggle(pageMenu, "Unlock All Icons", g_unlockIcons, {col2, r5}, menu_selector(MiniBotStudioPopup::onToggleUnlockIcons));

            addChip(pageMenu, "Instant Complete", {col1, r6}, menu_selector(MiniBotStudioPopup::onInstantComplete));
            addChip(pageMenu, "Reset Noclip Acc", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetAcc));
        }
        else if (m_activeTab == 4) {
            addToggle(pageMenu, "Layout Mode", g_layoutMode, {col1, r1}, menu_selector(MiniBotStudioPopup::onToggleLayout));
            addToggle(pageMenu, "No Pulse", g_noPulse, {col2, r1}, menu_selector(MiniBotStudioPopup::onToggleNoPulse));

            addToggle(pageMenu, "No Glow", g_noGlow, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleNoGlow));
            addToggle(pageMenu, "No Wave Pulse", g_noWavePulse, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleNoWavePulse));

            addToggle(pageMenu, "Solid Wave Trail", g_solidWaveTrail, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleSolidWave));
            addToggle(pageMenu, "Hide Player Trail", g_hideTrail, {col2, r3}, menu_selector(MiniBotStudioPopup::onToggleHideTrail));

            addToggle(pageMenu, "Hide Attempts", g_hideAttempts, {col1, r4}, menu_selector(MiniBotStudioPopup::onToggleHideAttempts));
            addChip(pageMenu, "Reset Visuals", {col2, r4}, menu_selector(MiniBotStudioPopup::onResetVisuals));

            auto waveTitle = CCLabelBMFont::create("Wave Trail Size", "bigFont.fnt");
            waveTitle->setColor(ccc3(20, 20, 20));
            waveTitle->setScale(0.3f);
            waveTitle->setPosition({184.f, r5});
            m_contentLayer->addChild(waveTitle);

            auto waveSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onWaveSlider), 0.65f);
            waveSlider->setValue(std::clamp(g_waveTrailSize / 4.0f, 0.f, 1.f));
            waveSlider->setPosition({332.f, r5});
            m_contentLayer->addChild(waveSlider);
        }
        else if (m_activeTab == 5) {
            addToggle(pageMenu, "Enable Top HUD", g_showHud, {col1, r1}, menu_selector(MiniBotStudioPopup::onToggleHud));
            addToggle(pageMenu, "Show CPS", g_hudShowCPS, {col2, r1}, menu_selector(MiniBotStudioPopup::onToggleHudCps));

            addToggle(pageMenu, "Show Noclip Acc", g_hudShowAcc, {col1, r2}, menu_selector(MiniBotStudioPopup::onToggleHudAcc));
            addToggle(pageMenu, "Show Tick/Frame", g_hudShowFrame, {col2, r2}, menu_selector(MiniBotStudioPopup::onToggleHudFrame));

            addToggle(pageMenu, "Show Speed", g_hudShowSpeed, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleHudSpeed));
            addChip(pageMenu, "Reset HUD Defaults", {col2, r3}, menu_selector(MiniBotStudioPopup::onResetHud));

            auto scaleTitle = CCLabelBMFont::create("HUD Scale", "bigFont.fnt");
            scaleTitle->setColor(ccc3(20, 20, 20));
            scaleTitle->setScale(0.3f);
            scaleTitle->setPosition({178.f, r4});
            m_contentLayer->addChild(scaleTitle);

            auto scaleSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onHudScaleSlider), 0.65f);
            scaleSlider->setValue(std::clamp((g_hudScale - 0.3f) / 1.0f, 0.f, 1.f));
            scaleSlider->setPosition({332.f, r4});
            m_contentLayer->addChild(scaleSlider);

            auto opTitle = CCLabelBMFont::create("HUD Opacity", "bigFont.fnt");
            opTitle->setColor(ccc3(20, 20, 20));
            opTitle->setScale(0.3f);
            opTitle->setPosition({180.f, r5});
            m_contentLayer->addChild(opTitle);

            auto opSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onHudOpacitySlider), 0.65f);
            opSlider->setValue(std::clamp(g_hudOpacity, 0.f, 1.f));
            opSlider->setPosition({332.f, r5});
            m_contentLayer->addChild(opSlider);
        }
    }

    void addToggle(CCMenu* menu, const char* label, bool on, CCPoint pos, SEL_MenuHandler cb) {
        float w = 152.f;
        float h = 25.f;
        auto card = CCScale9Sprite::create("square02_small.png");
        card->setColor(on ? ccc3(18, 18, 18) : ccc3(248, 248, 248));
        card->setContentSize({w, h});

        auto txt = CCLabelBMFont::create(label, "bigFont.fnt");
        txt->setColor(on ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
        txt->setScale(0.28f);
        txt->setAnchorPoint({0.f, 0.5f});
        txt->setPosition({8.f, h / 2.f});
        card->addChild(txt);

        auto badge = CCLabelBMFont::create(on ? "ON" : "OFF", "bigFont.fnt");
        badge->setColor(on ? ccc3(255, 255, 255) : ccc3(120, 120, 120));
        badge->setScale(0.26f);
        badge->setAnchorPoint({1.f, 0.5f});
        badge->setPosition({w - 8.f, h / 2.f});
        card->addChild(badge);

        auto btn = CCMenuItemSpriteExtra::create(card, this, cb);
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void addChip(CCMenu* menu, const char* label, CCPoint pos, SEL_MenuHandler cb, float w = 152.f) {
        float h = 25.f;
        auto card = CCScale9Sprite::create("square02_small.png");
        card->setColor(ccc3(20, 20, 20));
        card->setContentSize({w, h});

        auto txt = CCLabelBMFont::create(label, "bigFont.fnt");
        txt->setColor(ccc3(255, 255, 255));
        txt->setScale(0.29f);
        txt->setPosition({w / 2.f, h / 2.f});
        card->addChild(txt);

        auto btn = CCMenuItemSpriteExtra::create(card, this, cb);
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void update(float) override {
        if (!m_statusLabel) return;
        char buf[160];
        std::snprintf(
            buf, sizeof(buf),
            "Tick: %d | Inputs: %zu | CPS: %d | Acc: %.2f%% | Speed: %.6gx | %s",
            g_currentFrame, g_macro.size(), getCurrentCPS(), getNoclipAccuracy(), g_speed, g_activeFileName.c_str()
        );
        m_statusLabel->setString(buf);
    }

    void onSelectTab(CCObject* s) { m_activeTab = s->getTag(); rebuildAll(); }

    void onCycleMode(CCObject*) {
        if (g_mode == BotMode::Disabled) g_mode = BotMode::Record;
        else if (g_mode == BotMode::Record) g_mode = BotMode::Playback;
        else g_mode = BotMode::Disabled;
        rebuildAll();
    }
    void onClearBot(CCObject*) {
        g_macro.clear();
        g_checkpoints.clear();
        g_currentFrame = 0;
        g_playbackIndex = 0;
        rebuildAll();
    }
    void onTogglePracticeFix(CCObject*) { g_practiceFix = !g_practiceFix; rebuildAll(); }
    void onToggleIgnoreInput(CCObject*) { g_ignoreInput = !g_ignoreInput; rebuildAll(); }
    void onToggleAutoSaveWin(CCObject*) { g_autoSaveWin = !g_autoSaveWin; rebuildAll(); }
    void onToggleStopOnDeath(CCObject*) { g_stopOnDeath = !g_stopOnDeath; rebuildAll(); }
    void onToggleDualSync(CCObject*) { g_dualClickSync = !g_dualClickSync; rebuildAll(); }
    void onToggleReleasePause(CCObject*) { g_releaseOnPause = !g_releaseOnPause; rebuildAll(); }
    void onToggleEditorPlay(CCObject*) { g_editorPlayback = !g_editorPlayback; rebuildAll(); }
    void onToggleRng(CCObject*) { g_deterministicRng = !g_deterministicRng; rebuildAll(); }
    void onQuickSave(CCObject*) {
        auto p = ensureGdr2Ext(g_activeFileName);
        if (writeGdr2File(p)) {
            FLAlertLayer::create("MiniBot", ("Saved " + p.filename().string()).c_str(), "OK")->show();
        }
    }
    void onQuickLoad(CCObject*) {
        auto p = ensureGdr2Ext(g_activeFileName);
        if (readGdr2File(p)) {
            g_playbackIndex = 0;
            rebuildAll();
            FLAlertLayer::create("MiniBot", ("Loaded " + std::to_string(g_macro.size()) + " inputs").c_str(), "OK")->show();
        }
    }

    // Native iOS File Picker for .gdr2 replays
    void onPickGdr2File(CCObject*) {
        geode::utils::file::FilePickOptions opts;
        opts.defaultPath = getEclipseReplayDir();
        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "GD Replay Files (*.gdr2)";
        filter.files = {"*.gdr2", "*.gdr"};
        opts.filters.push_back(filter);

        geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, opts).listen(
            [](Result<std::optional<asp::fs::Path>>* res) {
                if (!res || !res->isOk()) return;
                auto opt = res->unwrap();
                if (!opt.has_value()) return;
                auto chosen = opt.value();
                if (readGdr2File(chosen)) {
                    g_lastPickedPath = chosen.string();
                    g_activeFileName = chosen.filename().string();
                    g_playbackIndex = 0;
                    if (g_activePopup) g_activePopup->rebuildAll();
                    FLAlertLayer::create(
                        "MiniBot",
                        ("Loaded " + chosen.filename().string() + " (" + std::to_string(g_macro.size()) + " inputs)").c_str(),
                        "OK"
                    )->show();
                } else {
                    FLAlertLayer::create("MiniBot", "Failed to read selected replay file.", "OK")->show();
                }
            }
        );
    }

    void onSaveNamedGdr2(CCObject*) { onQuickSave(nullptr); }
    void onLoadNamedGdr2(CCObject*) { onQuickLoad(nullptr); }
    void onToggleAutoLoad(CCObject*) { g_autoLoadLevel = !g_autoLoadLevel; rebuildAll(); }
    void onDeleteNamedGdr2(CCObject*) {
        auto p = ensureGdr2Ext(g_activeFileName);
        std::error_code ec;
        std::filesystem::remove(p.string(), ec);
        rebuildAll();
    }
    void onReloadPicked(CCObject*) {
        if (!g_lastPickedPath.empty() && readGdr2File(asp::fs::Path(g_lastPickedPath))) {
            g_playbackIndex = 0;
            rebuildAll();
            FLAlertLayer::create("MiniBot", "Reloaded picked .gdr2 file!", "OK")->show();
        }
    }

    void onResetSpeed(CCObject*) { g_speed = 1.0; rebuildAll(); }
    void onToggleFrameStep(CCObject*) { g_frameStepActive = !g_frameStepActive; rebuildAll(); }
    void onStepTick(CCObject*) {
        g_frameStepActive = true;
        g_frameStepPending = true;
        if (auto pl = PlayLayer::get()) pl->resume();
        this->onClose(nullptr);
    }
    void onToggle240Hz(CCObject*) { g_lock240Hz = !g_lock240Hz; rebuildAll(); }
    void onToggleNoMirror(CCObject*) { g_noMirror = !g_noMirror; rebuildAll(); }
    void onToggleGravity(CCObject*) { g_customGravity = !g_customGravity; rebuildAll(); }
    void onResetPhysics(CCObject*) {
        g_speed = 1.0;
        g_frameStepActive = false;
        g_customGravity = false;
        g_gravityScale = 1.0f;
        rebuildAll();
    }
    void onGravSlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_gravityScale = 0.2f + thumb->getValue() * 2.8f;
    }

    void onToggleNoclip(CCObject*) { g_noclip = !g_noclip; rebuildAll(); }
    void onToggleNoSpikes(CCObject*) { g_noSpikes = !g_noSpikes; rebuildAll(); }
    void onToggleNoSolids(CCObject*) { g_noSolids = !g_noSolids; rebuildAll(); }
    void onToggleJumpHack(CCObject*) { g_jumpHack = !g_jumpHack; rebuildAll(); }
    void onToggleFreeze(CCObject*) { g_freezePlayer = !g_freezePlayer; rebuildAll(); }
    void onToggleSafeMode(CCObject*) { g_safeMode = !g_safeMode; rebuildAll(); }
    void onToggleNoDeathFx(CCObject*) { g_noDeathEffect = !g_noDeathEffect; rebuildAll(); }
    void onToggleInstantRespawn(CCObject*) { g_instantRespawn = !g_instantRespawn; rebuildAll(); }
    void onToggleAutoPractice(CCObject*) { g_autoPractice = !g_autoPractice; rebuildAll(); }
    void onToggleUnlockIcons(CCObject*) { g_unlockIcons = !g_unlockIcons; rebuildAll(); }
    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            this->onClose(nullptr);
            pl->playEndAnimationToPos({0.f, 0.f});
        }
    }
    void onResetAcc(CCObject*) {
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;
        rebuildAll();
    }

    void onToggleLayout(CCObject*) { g_layoutMode = !g_layoutMode; rebuildAll(); }
    void onToggleNoPulse(CCObject*) { g_noPulse = !g_noPulse; rebuildAll(); }
    void onToggleNoGlow(CCObject*) { g_noGlow = !g_noGlow; rebuildAll(); }
    void onToggleNoWavePulse(CCObject*) { g_noWavePulse = !g_noWavePulse; rebuildAll(); }
    void onToggleSolidWave(CCObject*) { g_solidWaveTrail = !g_solidWaveTrail; rebuildAll(); }
    void onToggleHideTrail(CCObject*) { g_hideTrail = !g_hideTrail; rebuildAll(); }
    void onToggleHideAttempts(CCObject*) { g_hideAttempts = !g_hideAttempts; rebuildAll(); }
    void onResetVisuals(CCObject*) {
        g_layoutMode = false;
        g_noPulse = false;
        g_noGlow = false;
        g_noWavePulse = false;
        g_solidWaveTrail = false;
        g_hideTrail = false;
        g_hideAttempts = false;
        g_waveTrailSize = 1.0f;
        rebuildAll();
    }
    void onWaveSlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_waveTrailSize = thumb->getValue() * 4.0f;
    }

    void onToggleHud(CCObject*) { g_showHud = !g_showHud; rebuildAll(); }
    void onToggleHudCps(CCObject*) { g_hudShowCPS = !g_hudShowCPS; rebuildAll(); }
    void onToggleHudAcc(CCObject*) { g_hudShowAcc = !g_hudShowAcc; rebuildAll(); }
    void onToggleHudFrame(CCObject*) { g_hudShowFrame = !g_hudShowFrame; rebuildAll(); }
    void onToggleHudSpeed(CCObject*) { g_hudShowSpeed = !g_hudShowSpeed; rebuildAll(); }
    void onResetHud(CCObject*) {
        g_showHud = true;
        g_hudShowCPS = true;
        g_hudShowAcc = true;
        g_hudShowFrame = true;
        g_hudShowSpeed = true;
        g_hudScale = 0.62f;
        g_hudOpacity = 1.0f;
        rebuildAll();
    }
    void onHudScaleSlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_hudScale = 0.3f + thumb->getValue() * 1.0f;
    }
    void onHudOpacitySlider(CCObject* sender) {
        auto thumb = static_cast<SliderThumb*>(sender);
        g_hudOpacity = thumb->getValue();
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
        double effectiveDt = static_cast<double>(dt) * g_speed;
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
            if (g_dualClickSync) {
                g_macro.push_back({g_currentFrame, button, push, !player1});
            }
        }
        GJBaseGameLayer::handleButton(push, button, player1);
    }

    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objs, int count, float dt) {
        if (objs) {
            for (int i = 0; i < count; i++) {
                auto obj = (*objs)[i];
                if (!obj) continue;
                if (g_noSpikes && obj->m_objectType == GameObjectType::Hazard) return;
                if (g_noSolids && obj->m_objectType == GameObjectType::Solid) return;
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

        if (g_autoPractice && !m_isPracticeMode) {
            this->togglePracticeMode(true);
        }

        if (g_autoLoadLevel && level) {
            std::string lvlFile = std::string(level->m_levelName) + ".gdr2";
            auto p = ensureGdr2Ext(lvlFile);
            if (readGdr2File(p)) {
                g_activeFileName = lvlFile;
                g_playbackIndex = 0;
            }
        }

        auto win = CCDirector::sharedDirector()->getWinSize();
        m_fields->m_hudLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_fields->m_hudLabel->setScale(g_hudScale);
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
            m_fields->m_hudLabel->setScale(g_hudScale);
            m_fields->m_hudLabel->setOpacity(static_cast<GLubyte>(std::clamp(g_hudOpacity * 255.f, 0.f, 255.f)));
            if (g_showHud) {
                std::string hud;
                if (g_hudShowCPS) hud += "CPS: " + std::to_string(getCurrentCPS()) + "  ";
                if (g_hudShowAcc) {
                    char aBuf[32];
                    std::snprintf(aBuf, sizeof(aBuf), "Acc: %.2f%%  ", getNoclipAccuracy());
                    hud += aBuf;
                }
                if (g_hudShowFrame) hud += "Tick: " + std::to_string(g_currentFrame) + "  ";
                if (g_hudShowSpeed) {
                    char sBuf[32];
                    std::snprintf(sBuf, sizeof(sBuf), "%.4gx", g_speed);
                    hud += sBuf;
                }
                m_fields->m_hudLabel->setString(hud.c_str());
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        m_fields->m_diedThisTick = true;
        if (g_stopOnDeath && g_mode == BotMode::Record) {
            g_mode = BotMode::Disabled;
        }
        if (g_noclip) return;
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
        if (g_autoSaveWin && !g_macro.empty()) {
            writeGdr2File(ensureGdr2Ext(g_activeFileName));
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
    bool init() override {
        if (!MenuLayer::init()) return false;

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto sprite = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(BotMenuLayer::onOpenStudio));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, win.height - 46.f});
        menu->setZOrder(9999);
        this->addChild(menu);

        return true;
    }

    void onOpenStudio(CCObject*) {
        toggleStudioPopup();
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() override {
        PauseLayer::customSetup();

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto sprite = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(BotPauseLayer::onOpenStudio));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({win.width / 2.f, win.height - 46.f});
        menu->setZOrder(9999);
        this->addChild(menu);
    }

    void onOpenStudio(CCObject*) {
        toggleStudioPopup();
    }
};
