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
#include <Geode/modify/PlayerObject.hpp>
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
#include <optional>

using namespace geode::prelude;

struct ReplayAction {
    int frame = 0;
    int button = 1;
    bool push = false;
    bool player1 = true;
};

struct CheckpointSnapshot {
    int frame = 0;
    size_t actionCount = 0;
};

enum class BotState {
    Disabled,
    Record,
    Playback
};

// Core Replay State
static BotState g_botState = BotState::Disabled;
static int g_frame = 0;
static size_t g_playCursor = 0;
static std::vector<ReplayAction> g_actions;
static std::vector<CheckpointSnapshot> g_checkpoints;
static std::string g_activeReplayName = "replay";
static std::optional<asp::fs::Path> g_selectedReplayPath;

// Bot Settings
static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_autoSaveWin = false;
static bool g_stopOnDeath = false;
static bool g_dualClickSync = false;
static bool g_releaseFix = true;
static bool g_editorPlayback = false;
static bool g_deterministicRng = true;
static bool g_autoLoadLevelReplay = false;

// Speed & Physics Settings
static double g_speed = 1.0;
static bool g_frameStepEnabled = false;
static bool g_frameStepPulse = false;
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
static bool g_unlockIcons = false;

// Visual & Trail Hacks
static bool g_layoutMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_noWavePulse = false;
static bool g_solidWaveTrail = false;
static bool g_hideTrail = false;
static bool g_hideAttempts = false;
static float g_waveTrailSize = 1.0f;

// HUD Settings
static bool g_hudEnabled = true;
static bool g_hudShowCPS = true;
static bool g_hudShowAcc = true;
static bool g_hudShowTick = true;
static bool g_hudShowSpeed = true;
static float g_hudScale = 0.65f;
static float g_hudOpacity = 0.92f;

// Metrics
static int g_noclipTotalTicks = 0;
static int g_noclipDeathTicks = 0;
static std::deque<double> g_clicks;
static double g_clock = 0.0;

class MiniBotStudioPopup;
static MiniBotStudioPopup* g_studioPopup = nullptr;

// Eclipse-compatible .gdr2 directory helper using Geode v6 asp::fs::Path::parent()
static asp::fs::Path getEclipseReplaysDir() {
    auto dir = Mod::get()->getConfigDir().parent() / "eclipse.eclipse-menu" / "replays";
    (void)geode::utils::file::createDirectoryAll(dir);
    return dir;
}

static std::string sanitizeFileName(const std::string& raw) {
    std::string clean;
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            clean.push_back(c);
        } else if (c == ' ') {
            clean.push_back('_');
        }
    }
    if (clean.empty()) clean = "replay";
    return clean;
}

static void writeGdr2File(const asp::fs::Path& path, const std::string& levelName = "Unknown") {
    if (auto parent = path.parent(); !parent.empty()) {
        (void)geode::utils::file::createDirectoryAll(parent);
    }

    std::ofstream out(path.native(), std::ios::binary);
    if (!out.is_open()) return;

    const char magic[4] = {'G', 'D', 'R', '2'};
    uint32_t version = 2;
    uint32_t tps = 240;
    uint32_t count = static_cast<uint32_t>(g_actions.size());
    uint32_t nameLen = static_cast<uint32_t>(levelName.size());

    out.write(magic, 4);
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    out.write(reinterpret_cast<const char*>(&tps), sizeof(tps));
    out.write(reinterpret_cast<const char*>(&nameLen), sizeof(nameLen));
    if (nameLen > 0) out.write(levelName.data(), nameLen);
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));

    for (const auto& act : g_actions) {
        int32_t f = act.frame;
        uint8_t btn = static_cast<uint8_t>(act.button);
        uint8_t flags = (act.push ? 1 : 0) | (act.player1 ? 2 : 0);
        out.write(reinterpret_cast<const char*>(&f), sizeof(f));
        out.write(reinterpret_cast<const char*>(&btn), sizeof(btn));
        out.write(reinterpret_cast<const char*>(&flags), sizeof(flags));
    }
}

static bool readGdr2File(const asp::fs::Path& path) {
    std::ifstream in(path.native(), std::ios::binary);
    if (!in.is_open()) return false;

    char magic[4] = {0};
    in.read(magic, 4);
    if (in.gcount() != 4) return false;

    if (magic[0] == 'G' && magic[1] == 'D' && magic[2] == 'R') {
        uint32_t version = 0, tps = 240, nameLen = 0, count = 0;
        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&tps), sizeof(tps));
        in.read(reinterpret_cast<char*>(&nameLen), sizeof(nameLen));
        if (nameLen > 0 && nameLen < 4096) {
            in.seekg(nameLen, std::ios::cur);
        }
        in.read(reinterpret_cast<char*>(&count), sizeof(count));
        if (!in.good() || count > 5000000) return false;

        g_actions.clear();
        g_actions.reserve(count);
        for (uint32_t i = 0; i < count; i++) {
            int32_t f = 0;
            uint8_t btn = 1, flags = 0;
            in.read(reinterpret_cast<char*>(&f), sizeof(f));
            in.read(reinterpret_cast<char*>(&btn), sizeof(btn));
            in.read(reinterpret_cast<char*>(&flags), sizeof(flags));
            if (!in.good()) break;
            g_actions.push_back({f, static_cast<int>(btn), (flags & 1) != 0, (flags & 2) != 0});
        }
        return true;
    }

    in.clear();
    in.seekg(0, std::ios::beg);
    size_t n = 0;
    if (!(in >> n) || n > 5000000) return false;
    g_actions.clear();
    g_actions.reserve(n);
    for (size_t i = 0; i < n; i++) {
        int f, b, p, p1;
        if (in >> f >> b >> p >> p1) {
            g_actions.push_back({f, b, p != 0, p1 != 0});
        }
    }
    return true;
}

static asp::fs::Path getActiveGdr2Path() {
    if (g_selectedReplayPath.has_value()) {
        return *g_selectedReplayPath;
    }
    return getEclipseReplaysDir() / (sanitizeFileName(g_activeReplayName) + ".gdr2");
}

static double computeNoclipAccuracy() {
    if (g_noclipTotalTicks <= 0) return 100.0;
    int alive = std::max(0, g_noclipTotalTicks - g_noclipDeathTicks);
    return (static_cast<double>(alive) / static_cast<double>(g_noclipTotalTicks)) * 100.0;
}

static int computeCPS() {
    while (!g_clicks.empty() && (g_clock - g_clicks.front()) > 1.0) {
        g_clicks.pop_front();
    }
    return static_cast<int>(g_clicks.size());
}

// Solid Filled White Circle + Centered Inverted Black Square Trigger
static CCNode* createWhiteCircleBlackSquareTrigger() {
    auto root = CCNode::create();
    root->setContentSize({38.f, 38.f});
    root->ignoreAnchorPointForPosition(false);
    root->setAnchorPoint({0.5f, 0.5f});

    auto circleDraw = CCDrawNode::create();
    circleDraw->setPosition({19.f, 19.f});
    const int segments = 48;
    const float radius = 17.5f;
    CCPoint pts[segments];
    for (int i = 0; i < segments; i++) {
        float a = (2.f * 3.14159265f * i) / segments;
        pts[i] = CCPoint{std::cos(a) * radius, std::sin(a) * radius};
    }
    circleDraw->drawPolygon(pts, segments, ccc4f(1.f, 1.f, 1.f, 1.f), 1.5f, ccc4f(0.08f, 0.08f, 0.08f, 1.f));
    root->addChild(circleDraw, 1);

    auto innerSquare = CCScale9Sprite::create("square02_small.png");
    if (innerSquare) {
        innerSquare->setColor(ccc3(12, 12, 12));
        innerSquare->setOpacity(255);
        innerSquare->setContentSize({13.f, 13.f});
        innerSquare->setPosition({19.f, 19.f});
        root->addChild(innerSquare, 2);
    }

    return root;
}

class MiniBotStudioPopup : public geode::Popup {
protected:
    CCNode* m_sidebarNode = nullptr;
    CCNode* m_contentNode = nullptr;
    CCLabelBMFont* m_footerLabel = nullptr;
    int m_tab = 0;

    bool init() {
        if (!Popup::init(450.f, 275.f, "GJ_square01.png")) return false;
        this->setTitle("MINIBOT STUDIO");

        if (m_bgSprite) {
            m_bgSprite->setColor(ccc3(246, 246, 246));
        }
        if (m_title) {
            m_title->setColor(ccc3(15, 15, 15));
            m_title->setScale(0.62f);
        }

        auto sz = m_mainLayer->getContentSize();

        auto divider = CCLayerColor::create(ccc4(210, 210, 210, 255), 1.5f, sz.height - 62.f);
        divider->setPosition({116.f, 28.f});
        m_mainLayer->addChild(divider);

        auto footerBg = CCLayerColor::create(ccc4(230, 230, 230, 255), sz.width - 16.f, 20.f);
        footerBg->setPosition({8.f, 8.f});
        m_mainLayer->addChild(footerBg);

        m_footerLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_footerLabel->setColor(ccc3(20, 20, 20));
        m_footerLabel->setScale(0.58f);
        m_footerLabel->setPosition({sz.width / 2.f, 18.f});
        m_mainLayer->addChild(m_footerLabel);

        m_sidebarNode = CCNode::create();
        m_mainLayer->addChild(m_sidebarNode);

        m_contentNode = CCNode::create();
        m_mainLayer->addChild(m_contentNode);

        rebuildSidebar();
        rebuildTabContent();
        this->scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        g_studioPopup = nullptr;
        Popup::onClose(sender);
    }

    CCScale9Sprite* makeCard(float w, float h, ccColor3B col) {
        auto card = CCScale9Sprite::create("square02_small.png");
        card->setColor(col);
        card->setOpacity(255);
        card->setContentSize({w, h});
        return card;
    }

    void rebuildSidebar() {
        m_sidebarNode->removeAllChildren();
        auto sz = m_mainLayer->getContentSize();

        const char* tabs[6] = {
            "Bot & Replay",
            "GDR2 Picker",
            "Speed & Step",
            "Player Hacks",
            "Visual & Trail",
            "HUD & System"
        };

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_sidebarNode->addChild(menu);

        for (int i = 0; i < 6; i++) {
            bool active = (m_tab == i);
            auto card = makeCard(98.f, 28.f, active ? ccc3(18, 18, 18) : ccc3(226, 226, 226));
            auto lbl = CCLabelBMFont::create(tabs[i], "bigFont.fnt");
            lbl->setColor(active ? ccc3(255, 255, 255) : ccc3(22, 22, 22));
            lbl->setScale(0.28f);
            lbl->setPosition({49.f, 14.f});
            card->addChild(lbl);

            auto item = CCMenuItemSpriteExtra::create(card, this, menu_selector(MiniBotStudioPopup::onTabClick));
            item->setTag(i);
            item->setPosition({62.f, sz.height - 54.f - (i * 33.f)});
            menu->addChild(item);
        }
    }

    void addToggle(CCMenu* menu, const char* title, bool val, CCPoint pos, SEL_MenuHandler cb, float w = 152.f) {
        float h = 25.f;
        auto card = makeCard(w, h, val ? ccc3(20, 20, 20) : ccc3(228, 228, 228));

        auto lbl = CCLabelBMFont::create(title, "bigFont.fnt");
        lbl->setColor(val ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
        lbl->setScale(0.27f);
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setPosition({7.f, h / 2.f});
        card->addChild(lbl);

        auto pill = makeCard(28.f, 15.f, val ? ccc3(248, 248, 248) : ccc3(185, 185, 185));
        pill->setPosition({w - 19.f, h / 2.f});
        card->addChild(pill);

        auto st = CCLabelBMFont::create(val ? "ON" : "OFF", "bigFont.fnt");
        st->setColor(val ? ccc3(15, 15, 15) : ccc3(60, 60, 60));
        st->setScale(0.23f);
        st->setPosition({14.f, 7.5f});
        pill->addChild(st);

        auto btn = CCMenuItemSpriteExtra::create(card, this, cb);
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void addButton(CCMenu* menu, const char* title, CCPoint pos, SEL_MenuHandler cb, float w = 152.f, bool accent = true) {
        float h = 25.f;
        auto card = makeCard(w, h, accent ? ccc3(20, 20, 20) : ccc3(215, 215, 215));
        auto lbl = CCLabelBMFont::create(title, "bigFont.fnt");
        lbl->setColor(accent ? ccc3(255, 255, 255) : ccc3(20, 20, 20));
        lbl->setScale(0.28f);
        lbl->setPosition({w / 2.f, h / 2.f});
        card->addChild(lbl);

        auto btn = CCMenuItemSpriteExtra::create(card, this, cb);
        btn->setPosition(pos);
        menu->addChild(btn);
    }

    void addSliderRow(const char* labelText, float value, float minVal, float maxVal, CCPoint pos, SEL_MenuHandler onChange) {
        auto lbl = CCLabelBMFont::create(labelText, "bigFont.fnt");
        lbl->setColor(ccc3(20, 20, 20));
        lbl->setScale(0.27f);
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setPosition({pos.x - 150.f, pos.y + 11.f});
        m_contentNode->addChild(lbl);

        auto slider = Slider::create(this, onChange, 0.65f);
        float norm = (value - minVal) / (maxVal - minVal);
        slider->setValue(std::clamp(norm, 0.f, 1.f));
        slider->setPosition({pos.x, pos.y - 4.f});
        m_contentNode->addChild(slider);
    }

    void rebuildTabContent() {
        m_contentNode->removeAllChildren();
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_contentNode->addChild(menu);

        float col1 = 202.f;
        float col2 = 362.f;
        float r1 = 216.f;
        float r2 = 185.f;
        float r3 = 154.f;
        float r4 = 123.f;
        float r5 = 92.f;
        float r6 = 61.f;

        if (m_tab == 0) {
            const char* modeText = (g_botState == BotState::Record) ? "State: RECORDING" :
                                   (g_botState == BotState::Playback) ? "State: PLAYBACK" : "State: DISABLED";
            addButton(menu, modeText, {col1, r1}, menu_selector(MiniBotStudioPopup::onCycleBot));
            addButton(menu, "Clear Bot Inputs", {col2, r1}, menu_selector(MiniBotStudioPopup::onClearBot), 152.f, false);

            addToggle(menu, "Practice Fix", g_practiceFix, {col1, r2}, menu_selector(MiniBotStudioPopup::onPracticeFix));
            addToggle(menu, "Ignore Input", g_ignoreInput, {col2, r2}, menu_selector(MiniBotStudioPopup::onIgnoreInput));

            addToggle(menu, "Auto-Save Win", g_autoSaveWin, {col1, r3}, menu_selector(MiniBotStudioPopup::onAutoSaveWin));
            addToggle(menu, "Stop On Death", g_stopOnDeath, {col2, r3}, menu_selector(MiniBotStudioPopup::onStopOnDeath));

            addToggle(menu, "Dual Click Sync", g_dualClickSync, {col1, r4}, menu_selector(MiniBotStudioPopup::onDualSync));
            addToggle(menu, "Release Fix", g_releaseFix, {col2, r4}, menu_selector(MiniBotStudioPopup::onReleaseFix));

            addToggle(menu, "Editor Playback", g_editorPlayback, {col1, r5}, menu_selector(MiniBotStudioPopup::onEditorPlay));
            addToggle(menu, "Deterministic RNG", g_deterministicRng, {col2, r5}, menu_selector(MiniBotStudioPopup::onDetRng));

            addButton(menu, "Quick Save .gdr2", {col1, r6}, menu_selector(MiniBotStudioPopup::onQuickSave));
            addButton(menu, "Quick Load .gdr2", {col2, r6}, menu_selector(MiniBotStudioPopup::onQuickLoad));
        }
        else if (m_tab == 1) {
            auto header = CCLabelBMFont::create("Eclipse .gdr2 Replay Picker", "bigFont.fnt");
            header->setColor(ccc3(20, 20, 20));
            header->setScale(0.34f);
            header->setPosition({282.f, r1 + 4.f});
            m_contentNode->addChild(header);

            std::string displayPath = g_selectedReplayPath.has_value()
                ? g_selectedReplayPath->filename().string()
                : (g_activeReplayName + ".gdr2");

            auto selectedCard = makeCard(312.f, 26.f, ccc3(228, 228, 228));
            selectedCard->setPosition({282.f, r2});
            m_contentNode->addChild(selectedCard);

            auto selLbl = CCLabelBMFont::create(("Active: " + displayPath).c_str(), "chatFont.fnt");
            selLbl->setColor(ccc3(18, 18, 18));
            selLbl->setScale(0.68f);
            selLbl->setPosition({156.f, 13.f});
            selectedCard->addChild(selLbl);

            addButton(menu, "Pick .gdr2 File (iOS)", {282.f, r3}, menu_selector(MiniBotStudioPopup::onPickGdr2File), 312.f);

            auto nameInput = TextInput::create(195.f, "New replay name...", "chatFont.fnt");
            nameInput->setString(g_activeReplayName);
            nameInput->setPosition({224.f, r4});
            nameInput->setCallback([](const std::string& s) {
                if (!s.empty()) {
                    g_activeReplayName = sanitizeFileName(s);
                    g_selectedReplayPath.reset();
                }
            });
            m_contentNode->addChild(nameInput);

            addButton(menu, "Save As .gdr2", {382.f, r4}, menu_selector(MiniBotStudioPopup::onSaveNamedGdr2), 112.f);

            addButton(menu, "Reload Selected", {col1, r5}, menu_selector(MiniBotStudioPopup::onQuickLoad));
            addToggle(menu, "Auto-Load Level", g_autoLoadLevelReplay, {col2, r5}, menu_selector(MiniBotStudioPopup::onAutoLoadLevel));

            addButton(menu, "Export To Eclipse Dir", {282.f, r6}, menu_selector(MiniBotStudioPopup::onQuickSave), 312.f, false);
        }
        else if (m_tab == 2) {
            auto spLbl = CCLabelBMFont::create("Speedhack Multiplier", "bigFont.fnt");
            spLbl->setColor(ccc3(20, 20, 20));
            spLbl->setScale(0.32f);
            spLbl->setPosition({282.f, r1 + 4.f});
            m_contentNode->addChild(spLbl);

            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.12g", g_speed);
            auto speedInput = TextInput::create(205.f, "Speed...", "chatFont.fnt");
            speedInput->setString(buf);
            speedInput->setCommonFilter(CommonFilter::Float);
            speedInput->setPosition({228.f, r2});
            speedInput->setCallback([](const std::string& s) {
                if (s.empty()) return;
                char* end = nullptr;
                double v = std::strtod(s.c_str(), &end);
                if (end != s.c_str() && std::isfinite(v)) {
                    g_speed = std::clamp(v, 0.0000000000000000001, 700000000.0);
                }
            });
            m_contentNode->addChild(speedInput);

            addButton(menu, "Reset 1.0x", {388.f, r2}, menu_selector(MiniBotStudioPopup::onResetSpeed), 100.f);

            addToggle(menu, "Frame Stepper", g_frameStepEnabled, {col1, r3}, menu_selector(MiniBotStudioPopup::onToggleFrameStep));
            addButton(menu, "Step +1 Physics Tick", {col2, r3}, menu_selector(MiniBotStudioPopup::onStepTick));

            addToggle(menu, "Lock 240Hz Step", g_lock240Hz, {col1, r4}, menu_selector(MiniBotStudioPopup::onLock240));
            addToggle(menu, "Custom Gravity", g_customGravity, {col2, r4}, menu_selector(MiniBotStudioPopup::onCustomGravity));

            char gravBuf[48];
            std::snprintf(gravBuf, sizeof(gravBuf), "Gravity Scale: %.2fx", g_gravityScale);
            addSliderRow(gravBuf, g_gravityScale, 0.2f, 3.0f, {282.f, r5}, menu_selector(MiniBotStudioPopup::onGravitySlider));

            addToggle(menu, "No Mirror Portal", g_noMirror, {col1, r6}, menu_selector(MiniBotStudioPopup::onNoMirror));
            addButton(menu, "Reset Physics", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetPhysics), 152.f, false);
        }
        else if (m_tab == 3) {
            addToggle(menu, "Noclip", g_noclip, {col1, r1}, menu_selector(MiniBotStudioPopup::onNoclip));
            addToggle(menu, "No Spikes", g_noSpikes, {col2, r1}, menu_selector(MiniBotStudioPopup::onNoSpikes));

            addToggle(menu, "No Solids", g_noSolids, {col1, r2}, menu_selector(MiniBotStudioPopup::onNoSolids));
            addToggle(menu, "Jump Hack", g_jumpHack, {col2, r2}, menu_selector(MiniBotStudioPopup::onJumpHack));

            addToggle(menu, "Freeze Player", g_freezePlayer, {col1, r3}, menu_selector(MiniBotStudioPopup::onFreezePlayer));
            addToggle(menu, "Safe Mode", g_safeMode, {col2, r3}, menu_selector(MiniBotStudioPopup::onSafeMode));

            addToggle(menu, "No Death Effect", g_noDeathEffect, {col1, r4}, menu_selector(MiniBotStudioPopup::onNoDeathEffect));
            addToggle(menu, "Instant Respawn", g_instantRespawn, {col2, r4}, menu_selector(MiniBotStudioPopup::onInstantRespawn));

            addToggle(menu, "Auto Practice", g_autoPractice, {col1, r5}, menu_selector(MiniBotStudioPopup::onAutoPractice));
            addToggle(menu, "Unlock All Icons", g_unlockIcons, {col2, r5}, menu_selector(MiniBotStudioPopup::onUnlockIcons));

            addButton(menu, "Instant Complete", {col1, r6}, menu_selector(MiniBotStudioPopup::onInstantComplete));
            addButton(menu, "Reset Noclip Acc", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetAcc), 152.f, false);
        }
        else if (m_tab == 4) {
            addToggle(menu, "Layout Mode", g_layoutMode, {col1, r1}, menu_selector(MiniBotStudioPopup::onLayoutMode));
            addToggle(menu, "No Pulse", g_noPulse, {col2, r1}, menu_selector(MiniBotStudioPopup::onNoPulse));

            addToggle(menu, "No Glow", g_noGlow, {col1, r2}, menu_selector(MiniBotStudioPopup::onNoGlow));
            addToggle(menu, "No Wave Pulse", g_noWavePulse, {col2, r2}, menu_selector(MiniBotStudioPopup::onNoWavePulse));

            addToggle(menu, "Solid Wave Trail", g_solidWaveTrail, {col1, r3}, menu_selector(MiniBotStudioPopup::onSolidWave));
            addToggle(menu, "Hide Player Trail", g_hideTrail, {col2, r3}, menu_selector(MiniBotStudioPopup::onHideTrail));

            addToggle(menu, "Hide Attempts", g_hideAttempts, {col1, r4}, menu_selector(MiniBotStudioPopup::onHideAttempts));
            addButton(menu, "Reset Visuals", {col2, r4}, menu_selector(MiniBotStudioPopup::onResetVisuals), 152.f, false);

            char waveBuf[48];
            std::snprintf(waveBuf, sizeof(waveBuf), "Wave Trail Size: %.2fx", g_waveTrailSize);
            addSliderRow(waveBuf, g_waveTrailSize, 0.1f, 4.0f, {282.f, r5 - 4.f}, menu_selector(MiniBotStudioPopup::onWaveSizeSlider));
        }
        else if (m_tab == 5) {
            addToggle(menu, "Enable Top HUD", g_hudEnabled, {col1, r1}, menu_selector(MiniBotStudioPopup::onHudEnabled));
            addToggle(menu, "Show CPS", g_hudShowCPS, {col2, r1}, menu_selector(MiniBotStudioPopup::onHudCPS));

            addToggle(menu, "Show Noclip Acc", g_hudShowAcc, {col1, r2}, menu_selector(MiniBotStudioPopup::onHudAcc));
            addToggle(menu, "Show Tick/Frame", g_hudShowTick, {col2, r2}, menu_selector(MiniBotStudioPopup::onHudTick));

            addToggle(menu, "Show Speed", g_hudShowSpeed, {col1, r3}, menu_selector(MiniBotStudioPopup::onHudSpeed));
            addButton(menu, "Reset HUD Defaults", {col2, r3}, menu_selector(MiniBotStudioPopup::onResetHud), 152.f, false);

            char scBuf[48];
            std::snprintf(scBuf, sizeof(scBuf), "HUD Scale: %.2fx", g_hudScale);
            addSliderRow(scBuf, g_hudScale, 0.3f, 1.4f, {282.f, r4 - 2.f}, menu_selector(MiniBotStudioPopup::onHudScaleSlider));

            char opBuf[48];
            std::snprintf(opBuf, sizeof(opBuf), "HUD Opacity: %d%%", static_cast<int>(g_hudOpacity * 100.f));
            addSliderRow(opBuf, g_hudOpacity, 0.15f, 1.0f, {282.f, r6 + 4.f}, menu_selector(MiniBotStudioPopup::onHudOpacitySlider));
        }
    }

    void update(float) override {
        if (!m_footerLabel) return;
        char buf[160];
        std::snprintf(
            buf, sizeof(buf),
            "Tick: %d | Actions: %zu | CPS: %d | Acc: %.2f%% | Speed: %.6gx",
            g_frame, g_actions.size(), computeCPS(), computeNoclipAccuracy(), g_speed
        );
        m_footerLabel->setString(buf);
    }

    void onTabClick(CCObject* sender) {
        m_tab = sender->getTag();
        rebuildSidebar();
        rebuildTabContent();
    }

    void onCycleBot(CCObject*) {
        if (g_botState == BotState::Disabled) g_botState = BotState::Record;
        else if (g_botState == BotState::Record) g_botState = BotState::Playback;
        else g_botState = BotState::Disabled;
        rebuildTabContent();
    }
    void onClearBot(CCObject*) {
        g_actions.clear();
        g_checkpoints.clear();
        g_frame = 0;
        g_playCursor = 0;
        rebuildTabContent();
    }
    void onPracticeFix(CCObject*) { g_practiceFix = !g_practiceFix; rebuildTabContent(); }
    void onIgnoreInput(CCObject*) { g_ignoreInput = !g_ignoreInput; rebuildTabContent(); }
    void onAutoSaveWin(CCObject*) { g_autoSaveWin = !g_autoSaveWin; rebuildTabContent(); }
    void onStopOnDeath(CCObject*) { g_stopOnDeath = !g_stopOnDeath; rebuildTabContent(); }
    void onDualSync(CCObject*) { g_dualClickSync = !g_dualClickSync; rebuildTabContent(); }
    void onReleaseFix(CCObject*) { g_releaseFix = !g_releaseFix; rebuildTabContent(); }
    void onEditorPlay(CCObject*) { g_editorPlayback = !g_editorPlayback; rebuildTabContent(); }
    void onDetRng(CCObject*) { g_deterministicRng = !g_deterministicRng; rebuildTabContent(); }

    void onQuickSave(CCObject*) {
        auto p = getActiveGdr2Path();
        writeGdr2File(p, g_activeReplayName);
        FLAlertLayer::create("MiniBot", ("Saved .gdr2:\n" + p.filename().string()).c_str(), "OK")->show();
    }
    void onQuickLoad(CCObject*) {
        auto p = getActiveGdr2Path();
        if (readGdr2File(p)) {
            g_frame = 0;
            g_playCursor = 0;
            rebuildTabContent();
            FLAlertLayer::create("MiniBot", ("Loaded " + std::to_string(g_actions.size()) + " inputs from\n" + p.filename().string()).c_str(), "OK")->show();
        } else {
            FLAlertLayer::create("MiniBot", "Could not open .gdr2 file.", "OK")->show();
        }
    }

    void onPickGdr2File(CCObject*) {
        geode::utils::file::FilePickOptions opts;
        opts.defaultPath = getEclipseReplaysDir();
        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "Geometry Dash Replays (*.gdr2)";
        filter.files = {"*.gdr2", "*.gdr"};
        opts.filters.push_back(filter);

        async::runtime().spawn([opts]() -> arc::Future<> {
            auto res = co_await geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, opts);
            if (res.isOk()) {
                auto pickedOpt = res.unwrap();
                if (pickedOpt.has_value()) {
                    g_selectedReplayPath = *pickedOpt;
                    g_activeReplayName = pickedOpt->stem().string();
                    if (readGdr2File(*pickedOpt)) {
                        g_frame = 0;
                        g_playCursor = 0;
                        if (g_studioPopup) g_studioPopup->rebuildTabContent();
                        FLAlertLayer::create("MiniBot", ("Loaded .gdr2 (" + std::to_string(g_actions.size()) + " actions)").c_str(), "OK")->show();
                    }
                }
            }
        });
    }

    void onSaveNamedGdr2(CCObject*) {
        auto p = getEclipseReplaysDir() / (sanitizeFileName(g_activeReplayName) + ".gdr2");
        g_selectedReplayPath = p;
        writeGdr2File(p, g_activeReplayName);
        rebuildTabContent();
        FLAlertLayer::create("MiniBot", ("Saved to Eclipse replays:\n" + p.filename().string()).c_str(), "OK")->show();
    }
    void onAutoLoadLevel(CCObject*) { g_autoLoadLevelReplay = !g_autoLoadLevelReplay; rebuildTabContent(); }

    void onResetSpeed(CCObject*) { g_speed = 1.0; rebuildTabContent(); }
    void onToggleFrameStep(CCObject*) { g_frameStepEnabled = !g_frameStepEnabled; rebuildTabContent(); }
    void onStepTick(CCObject*) {
        g_frameStepEnabled = true;
        g_frameStepPulse = true;
        if (auto pl = PlayLayer::get()) pl->resume();
        this->onClose(nullptr);
    }
    void onLock240(CCObject*) { g_lock240Hz = !g_lock240Hz; rebuildTabContent(); }
    void onCustomGravity(CCObject*) { g_customGravity = !g_customGravity; rebuildTabContent(); }
    void onGravitySlider(CCObject* sender) {
        auto s = static_cast<Slider*>(sender);
        g_gravityScale = 0.2f + s->getValue() * (3.0f - 0.2f);
    }
    void onNoMirror(CCObject*) { g_noMirror = !g_noMirror; rebuildTabContent(); }
    void onResetPhysics(CCObject*) {
        g_speed = 1.0;
        g_frameStepEnabled = false;
        g_lock240Hz = false;
        g_customGravity = false;
        g_gravityScale = 1.0f;
        g_noMirror = false;
        rebuildTabContent();
    }

    void onNoclip(CCObject*) { g_noclip = !g_noclip; rebuildTabContent(); }
    void onNoSpikes(CCObject*) { g_noSpikes = !g_noSpikes; rebuildTabContent(); }
    void onNoSolids(CCObject*) { g_noSolids = !g_noSolids; rebuildTabContent(); }
    void onJumpHack(CCObject*) { g_jumpHack = !g_jumpHack; rebuildTabContent(); }
    void onFreezePlayer(CCObject*) { g_freezePlayer = !g_freezePlayer; rebuildTabContent(); }
    void onSafeMode(CCObject*) { g_safeMode = !g_safeMode; rebuildTabContent(); }
    void onNoDeathEffect(CCObject*) { g_noDeathEffect = !g_noDeathEffect; rebuildTabContent(); }
    void onInstantRespawn(CCObject*) { g_instantRespawn = !g_instantRespawn; rebuildTabContent(); }
    void onAutoPractice(CCObject*) { g_autoPractice = !g_autoPractice; rebuildTabContent(); }
    void onUnlockIcons(CCObject*) { g_unlockIcons = !g_unlockIcons; rebuildTabContent(); }
    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            this->onClose(nullptr);
            pl->playEndAnimationToPos({0.f, 0.f});
        }
    }
    void onResetAcc(CCObject*) {
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;
    }

    void onLayoutMode(CCObject*) { g_layoutMode = !g_layoutMode; rebuildTabContent(); }
    void onNoPulse(CCObject*) { g_noPulse = !g_noPulse; rebuildTabContent(); }
    void onNoGlow(CCObject*) { g_noGlow = !g_noGlow; rebuildTabContent(); }
    void onNoWavePulse(CCObject*) { g_noWavePulse = !g_noWavePulse; rebuildTabContent(); }
    void onSolidWave(CCObject*) { g_solidWaveTrail = !g_solidWaveTrail; rebuildTabContent(); }
    void onHideTrail(CCObject*) { g_hideTrail = !g_hideTrail; rebuildTabContent(); }
    void onHideAttempts(CCObject*) { g_hideAttempts = !g_hideAttempts; rebuildTabContent(); }
    void onWaveSizeSlider(CCObject* sender) {
        auto s = static_cast<Slider*>(sender);
        g_waveTrailSize = 0.1f + s->getValue() * (4.0f - 0.1f);
    }
    void onResetVisuals(CCObject*) {
        g_layoutMode = false;
        g_noPulse = false;
        g_noGlow = false;
        g_noWavePulse = false;
        g_solidWaveTrail = false;
        g_hideTrail = false;
        g_hideAttempts = false;
        g_waveTrailSize = 1.0f;
        rebuildTabContent();
    }

    void onHudEnabled(CCObject*) { g_hudEnabled = !g_hudEnabled; rebuildTabContent(); }
    void onHudCPS(CCObject*) { g_hudShowCPS = !g_hudShowCPS; rebuildTabContent(); }
    void onHudAcc(CCObject*) { g_hudShowAcc = !g_hudShowAcc; rebuildTabContent(); }
    void onHudTick(CCObject*) { g_hudShowTick = !g_hudShowTick; rebuildTabContent(); }
    void onHudSpeed(CCObject*) { g_hudShowSpeed = !g_hudShowSpeed; rebuildTabContent(); }
    void onHudScaleSlider(CCObject* sender) {
        auto s = static_cast<Slider*>(sender);
        g_hudScale = 0.3f + s->getValue() * (1.4f - 0.3f);
    }
    void onHudOpacitySlider(CCObject* sender) {
        auto s = static_cast<Slider*>(sender);
        g_hudOpacity = 0.15f + s->getValue() * (1.0f - 0.15f);
    }
    void onResetHud(CCObject*) {
        g_hudEnabled = true;
        g_hudShowCPS = true;
        g_hudShowAcc = true;
        g_hudShowTick = true;
        g_hudShowSpeed = true;
        g_hudScale = 0.65f;
        g_hudOpacity = 0.92f;
        rebuildTabContent();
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
    if (g_studioPopup) {
        g_studioPopup->removeFromParent();
        g_studioPopup = nullptr;
    } else {
        auto p = MiniBotStudioPopup::create();
        g_studioPopup = p;
        p->show();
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
        g_clock += static_cast<double>(dt);
        if (g_frameStepEnabled) {
            if (g_frameStepPulse) {
                g_frameStepPulse = false;
                CCScheduler::update(1.0f / 240.0f);
            }
            return;
        }
        if (g_lock240Hz) {
            CCScheduler::update(1.0f / 240.0f);
            return;
        }
        double eff = static_cast<double>(dt) * g_speed;
        if (eff > 0.25) eff = 0.25;
        CCScheduler::update(static_cast<float>(eff));
    }
};

class $modify(BotGameLayer, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (g_freezePlayer && m_player1) {
            return;
        }

        if (g_botState == BotState::Playback) {
            while (g_playCursor < g_actions.size() && g_actions[g_playCursor].frame <= g_frame) {
                auto& act = g_actions[g_playCursor];
                GJBaseGameLayer::handleButton(act.push, act.button, act.player1);
                if (g_dualClickSync) {
                    GJBaseGameLayer::handleButton(act.push, act.button, !act.player1);
                }
                g_playCursor++;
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
            g_frame++;
        }
    }

    void handleButton(bool push, int button, bool player1) {
        if (push) {
            g_clicks.push_back(g_clock);
        }
        if (g_botState == BotState::Playback && g_ignoreInput) {
            return;
        }
        if (g_botState == BotState::Record) {
            g_actions.push_back({g_frame, button, push, player1});
        }
        GJBaseGameLayer::handleButton(push, button, player1);
        if (g_dualClickSync) {
            GJBaseGameLayer::handleButton(push, button, !player1);
        }
    }

    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objs, int count, float dt) {
        if ((g_noSpikes || g_noSolids) && objs) {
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
        CCLabelBMFont* m_hud = nullptr;
        bool m_diedTick = false;
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;

        if (level) {
            g_activeReplayName = sanitizeFileName(level->m_levelName);
            if (g_autoLoadLevelReplay) {
                auto p = getEclipseReplaysDir() / (g_activeReplayName + ".gdr2");
                if (readGdr2File(p)) {
                    g_selectedReplayPath = p;
                }
            }
        }

        auto win = CCDirector::sharedDirector()->getWinSize();
        m_fields->m_hud = CCLabelBMFont::create("", "chatFont.fnt");
        m_fields->m_hud->setAnchorPoint({0.f, 1.f});
        m_fields->m_hud->setPosition({10.f, win.height - 8.f});
        m_fields->m_hud->setZOrder(600);
        this->addChild(m_fields->m_hud);

        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        g_noclipTotalTicks++;
        if (m_fields->m_diedTick) {
            g_noclipDeathTicks++;
            m_fields->m_diedTick = false;
        }

        if (m_attemptLabel) {
            m_attemptLabel->setVisible(!g_hideAttempts);
        }

        if (m_fields->m_hud) {
            m_fields->m_hud->setVisible(g_hudEnabled);
            m_fields->m_hud->setScale(g_hudScale);
            m_fields->m_hud->setOpacity(static_cast<GLubyte>(g_hudOpacity * 255.f));
            if (g_hudEnabled) {
                std::string text;
                if (g_hudShowCPS) text += "CPS: " + std::to_string(computeCPS()) + "  ";
                if (g_hudShowAcc) {
                    char b[32];
                    std::snprintf(b, sizeof(b), "Acc: %.2f%%  ", computeNoclipAccuracy());
                    text += b;
                }
                if (g_hudShowTick) text += "Tick: " + std::to_string(g_frame) + "  ";
                if (g_hudShowSpeed) {
                    char b[32];
                    std::snprintf(b, sizeof(b), "Speed: %.4gx", g_speed);
                    text += b;
                }
                m_fields->m_hud->setString(text.c_str());
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        m_fields->m_diedTick = true;
        if (g_noclip) return;
        if (g_stopOnDeath && g_botState != BotState::Disabled) {
            g_botState = BotState::Disabled;
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_frameStepEnabled = false;
        g_noclipTotalTicks = 0;
        g_noclipDeathTicks = 0;

        if (g_practiceFix && m_isPracticeMode && !g_checkpoints.empty()) {
            auto& cp = g_checkpoints.back();
            g_frame = cp.frame;
            if (g_botState == BotState::Record) {
                if (g_actions.size() > cp.actionCount) {
                    g_actions.resize(cp.actionCount);
                }
                if (g_releaseFix) {
                    g_actions.push_back({g_frame, 1, false, true});
                    g_actions.push_back({g_frame, 1, false, false});
                }
            } else if (g_botState == BotState::Playback) {
                g_playCursor = cp.actionCount;
            }
        } else {
            g_frame = 0;
            g_playCursor = 0;
            g_checkpoints.clear();
            if (g_botState == BotState::Record) {
                g_actions.clear();
            }
        }
    }

    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        g_checkpoints.push_back({g_frame, g_actions.size()});
    }

    void removeCheckpoint(bool first) {
        PlayLayer::removeCheckpoint(first);
        if (!g_checkpoints.empty()) {
            g_checkpoints.pop_back();
        }
    }

    void levelComplete() {
        if (g_autoSaveWin && !g_actions.empty()) {
            writeGdr2File(getActiveGdr2Path(), g_activeReplayName);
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
        auto spr = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(BotMenuLayer::onOpenStudio));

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
        auto spr = createWhiteCircleBlackSquareTrigger();
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(BotPauseLayer::onOpenStudio));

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
