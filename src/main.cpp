cpp
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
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
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>
#include <optional>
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

static BotMode g_mode = BotMode::Disabled;
static int g_currentFrame = 0;
static size_t g_playbackIndex = 0;
static double g_speed = 1.0;
static float g_gravityScale = 1.0f;
static float g_waveTrailSize = 1.0f;
static float g_hudScale = 0.62f;
static int g_hudOpacity = 255;

static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_autoSaveWin = false;
static bool g_stopOnDeath = false;
static bool g_releaseFix = true;
static bool g_dualSync = false;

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
static bool g_customGravity = false;
static bool g_noMirror = false;

static bool g_layoutMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_noWavePulse = false;
static bool g_solidWaveTrail = false;
static bool g_hideTrail = false;
static bool g_hideAttempts = false;

static bool g_showHud = true;
static bool g_hudCps = true;
static bool g_hudAcc = true;
static bool g_hudTick = false;
static bool g_hudSpeed = false;

static bool g_frameStepActive = false;
static bool g_frameStepPending = false;
static bool g_lock240Hz = false;

static int g_noclipTotalTicks = 0;
static int g_noclipDeathTicks = 0;
static std::deque<double> g_clickTimestamps;
static double g_sessionClock = 0.0;

static std::vector<MacroInput> g_macro;
static std::vector<CheckpointData> g_checkpoints;
static std::optional<asp::fs::Path> g_selectedReplayPath = std::nullopt;
static std::string g_activeReplayName = "macro.gdr2";

class MiniBotStudioPopup;
static MiniBotStudioPopup* g_activePopup = nullptr;

static asp::fs::Path getEclipseReplaysDir() {
    auto configDir = Mod::get()->getConfigDir();
    auto parentOpt = configDir.parent();
    asp::fs::Path baseDir = parentOpt.has_value() ? asp::fs::Path(parentOpt.value()) : configDir;
    auto dir = baseDir / "eclipse.eclipse-menu" / "replays";
    (void)geode::utils::file::createDirectoryAll(dir);
    return dir;
}

static asp::fs::Path getCurrentReplayFullPath() {
    if (g_selectedReplayPath.has_value()) {
        return g_selectedReplayPath.value();
    }
    return getEclipseReplaysDir() / g_activeReplayName;
}

static void saveReplayFile(const asp::fs::Path& path) {
    if (auto parentOpt = path.parent(); parentOpt.has_value()) {
        (void)geode::utils::file::createDirectoryAll(asp::fs::Path(parentOpt.value()));
    }
    std::string pathStr(path.native());
    std::ofstream out(pathStr, std::ios::binary);
    if (!out.is_open()) return;

    const char magic[4] = {'G', 'D', 'R', '2'};
    out.write(magic, 4);
    uint32_t version = 2;
    uint32_t count = static_cast<uint32_t>(g_macro.size());
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));

    for (const auto& m : g_macro) {
        int32_t f = m.frame;
        uint8_t btn = static_cast<uint8_t>(m.button);
        uint8_t flags = (m.push ? 1 : 0) | (m.player1 ? 2 : 0);
        out.write(reinterpret_cast<const char*>(&f), sizeof(f));
        out.write(reinterpret_cast<const char*>(&btn), sizeof(btn));
        out.write(reinterpret_cast<const char*>(&flags), sizeof(flags));
    }
}

static bool loadReplayFile(const asp::fs::Path& path) {
    std::string pathStr(path.native());
    std::ifstream in(pathStr, std::ios::binary);
    if (!in.is_open()) return false;

    char magic[4] = {0};
    in.read(magic, 4);
    if (magic[0] == 'G' && magic[1] == 'D' && magic[2] == 'R' && magic[3] == '2') {
        uint32_t version = 0;
        uint32_t count = 0;
        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&count), sizeof(count));
        if (!in.good() || count > 5000000) return false;

        g_macro.clear();
        g_macro.reserve(count);
        for (uint32_t i = 0; i < count; i++) {
            int32_t f = 0;
            uint8_t btn = 1;
            uint8_t flags = 0;
            in.read(reinterpret_cast<char*>(&f), sizeof(f));
            in.read(reinterpret_cast<char*>(&btn), sizeof(btn));
            in.read(reinterpret_cast<char*>(&flags), sizeof(flags));
            if (!in.good()) break;
            g_macro.push_back({f, static_cast<int>(btn), (flags & 1) != 0, (flags & 2) != 0});
        }
        return true;
    }

    in.clear();
    in.seekg(0);
    size_t n = 0;
    if (!(in >> n) || n > 5000000) return false;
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

static CCNode* createWhiteCircleBlackSquareTrigger() {
    auto root = CCNode::create();
    root->setContentSize({38.f, 38.f});
    root->ignoreAnchorPointForPosition(false);
    root->setAnchorPoint({0.5f, 0.5f});

    auto draw = CCDrawNode::create();
    draw->setPosition({19.f, 19.f});
    const int segs = 48;
    const float radius = 17.5f;
    CCPoint pts[segs];
    for (int i = 0; i < segs; i++) {
        float a = (2.f * 3.14159265f * i) / segs;
        pts[i] = CCPoint{std::cos(a) * radius, std::sin(a) * radius};
    }
    draw->drawPolygon(pts, segs, ccc4f(1.f, 1.f, 1.f, 1.f), 1.5f, ccc4f(0.08f, 0.08f, 0.08f, 1.f));
    root->addChild(draw);

    auto innerSq = CCScale9Sprite::create("square02_small.png");
    if (innerSq) {
        innerSq->setColor(ccc3(10, 10, 10));
        innerSq->setContentSize({13.f, 13.f});
        innerSq->setPosition({19.f, 19.f});
        root->addChild(innerSq);
    }

    return root;
}

class MiniBotStudioPopup : public geode::Popup {
protected:
    CCLayer* m_contentLayer = nullptr;
    CCLabelBMFont* m_footerLabel = nullptr;
    int m_tab = 0;

    bool init() {
        if (!Popup::init(456.f, 278.f, "GJ_square01.png")) return false;
        this->setTitle("MINIBOT STUDIO");

        if (m_bgSprite) {
            m_bgSprite->setColor(ccc3(244, 244, 244));
        }
        if (m_title) {
            m_title->setColor(ccc3(15, 15, 15));
            m_title->setScale(0.65f);
        }

        auto sz = m_mainLayer->getContentSize();

        auto sidebarBg = CCScale9Sprite::create("square02_small.png");
        sidebarBg->setColor(ccc3(222, 222, 222));
        sidebarBg->setContentSize({104.f, sz.height - 58.f});
        sidebarBg->setPosition({62.f, sz.height / 2.f - 4.f});
        m_mainLayer->addChild(sidebarBg);

        auto cardAreaBg = CCScale9Sprite::create("square02_small.png");
        cardAreaBg->setColor(ccc3(234, 234, 234));
        cardAreaBg->setContentSize({sz.width - 130.f, sz.height - 58.f});
        cardAreaBg->setPosition({118.f + (sz.width - 130.f) / 2.f, sz.height / 2.f - 4.f});
        m_mainLayer->addChild(cardAreaBg);

        m_contentLayer = CCLayer::create();
        m_mainLayer->addChild(m_contentLayer);

        m_footerLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_footerLabel->setColor(ccc3(25, 25, 25));
        m_footerLabel->setScale(0.58f);
        m_footerLabel->setPosition({sz.width / 2.f, 14.f});
        m_mainLayer->addChild(m_footerLabel);

        rebuildUI();
        this->scheduleUpdate();
        return true;
    }

    void onClose(CCObject* sender) override {
        g_activePopup = nullptr;
        Popup::onClose(sender);
    }

    void addToggleCard(CCMenu* menu, const char* label, bool on, CCPoint pos, SEL_MenuHandler cb, float w = 152.f) {
        auto card = CCScale9Sprite::create("square02_small.png");
        card->setColor(on ? ccc3(22, 22, 22) : ccc3(250, 250, 250));
        card->setContentSize({w, 24.f});

        auto title = CCLabelBMFont::create(label, "bigFont.fnt");
        title->setColor(on ? ccc3(255, 255, 255) : ccc3(22, 22, 22));
        title->setScale(0.28f);
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({7.f, 12.f});
        card->addChild(title);

        auto pill = CCLabelBMFont::create(on ? "ON" : "OFF", "bigFont.fnt");
        pill->setColor(on ? ccc3(120, 255, 150) : ccc3(135, 135, 135));
        pill->setScale(0.27f);
        pill->setAnchorPoint({1.f, 0.5f});
        pill->setPosition({w - 7.f, 12.f});
        card->addChild(pill);

        auto item = CCMenuItemSpriteExtra::create(card, this, cb);
        item->setPosition(pos);
        menu->addChild(item);
    }

Use code with caution.
void addActionButton(CCMenu* menu, const char* label, CCPoint pos, SEL_MenuHandler cb, float w = 152.f, ccColor3B bg = ccc3(28, 28, 28)) {
auto card = CCScale9Sprite::create("square02_small.png");
card->setColor(bg);
card->setContentSize({w, 24.f});
auto title = CCLabelBMFont::create(label, "bigFont.fnt");
title->setColor(ccc3(255, 255, 255));
title->setScale(0.29f);
title->setPosition({w / 2.f, 12.f});
card->addChild(title);
auto item = CCMenuItemSpriteExtra::create(card, this, cb);
item->setPosition(pos);
menu->addChild(item);
}
void rebuildUI() {
auto sz = m_mainLayer->getContentSize();
m_contentLayer->removeAllChildren();
auto menu = CCMenu::create();
menu->setPosition({0.f, 0.f});
m_contentLayer->addChild(menu);
const char* tabs[6] = {
"Bot & Replay",
"GDR2 Picker",
"Speed & Step",
"Player Hacks",
"Visual & Trail",
"HUD & System"
};
for (int i = 0; i < 6; i++) {
bool active = (m_tab == i);
auto tabCard = CCScale9Sprite::create("square02_small.png");
tabCard->setColor(active ? ccc3(18, 18, 18) : ccc3(242, 242, 242));
tabCard->setContentSize({94.f, 26.f});
auto lbl = CCLabelBMFont::create(tabs[i], "bigFont.fnt");
lbl->setColor(active ? ccc3(255, 255, 255) : ccc3(25, 25, 25));
lbl->setScale(0.27f);
lbl->setPosition({47.f, 13.f});
tabCard->addChild(lbl);
auto btn = CCMenuItemSpriteExtra::create(tabCard, this, menu_selector(MiniBotStudioPopup::onTab));
btn->setTag(i);
btn->setPosition({62.f, sz.height - 54.f - i * 31.f});
menu->addChild(btn);
}
float col1 = 200.f;
float col2 = 362.f;
float r1 = sz.height - 52.f;
float r2 = sz.height - 82.f;
float r3 = sz.height - 112.f;
float r4 = sz.height - 142.f;
float r5 = sz.height - 172.f;
float r6 = sz.height - 202.f;
if (m_tab == 0) {
const char* modeStr = (g_mode == BotMode::Record) ? "Bot: RECORDING" :
(g_mode == BotMode::Playback) ? "Bot: PLAYBACK" : "Bot: DISABLED";
ccColor3B modeCol = (g_mode == BotMode::Record) ? ccc3(185, 35, 35) :
(g_mode == BotMode::Playback) ? ccc3(30, 130, 65) : ccc3(35, 35, 35);
addActionButton(menu, modeStr, {col1, r1}, menu_selector(MiniBotStudioPopup::onCycleMode), 152.f, modeCol);
addActionButton(menu, "Clear Bot Buffer", {col2, r1}, menu_selector(MiniBotStudioPopup::onClearBot));
addToggleCard(menu, "Practice Fix", g_practiceFix, {col1, r2}, menu_selector(MiniBotStudioPopup::onPracticeFix));
addToggleCard(menu, "Ignore Input", g_ignoreInput, {col2, r2}, menu_selector(MiniBotStudioPopup::onIgnoreInput));
addToggleCard(menu, "Auto-Save Win", g_autoSaveWin, {col1, r3}, menu_selector(MiniBotStudioPopup::onAutoSaveWin));
addToggleCard(menu, "Stop On Death", g_stopOnDeath, {col2, r3}, menu_selector(MiniBotStudioPopup::onStopOnDeath));
addToggleCard(menu, "Dual Click Sync", g_dualSync, {col1, r4}, menu_selector(MiniBotStudioPopup::onDualSync));
addToggleCard(menu, "Release Fix", g_releaseFix, {col2, r4}, menu_selector(MiniBotStudioPopup::onReleaseFix));
addActionButton(menu, "Quick Save .gdr2", {col1, r5}, menu_selector(MiniBotStudioPopup::onQuickSave));
addActionButton(menu, "Quick Load .gdr2", {col2, r5}, menu_selector(MiniBotStudioPopup::onQuickLoad));
addActionButton(menu, "Trim Last 10 Ticks", {col1, r6}, menu_selector(MiniBotStudioPopup::onTrimTail));
addActionButton(menu, "Reset Frame to 0", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetFrame));
}
else if (m_tab == 1) {
std::string displayPath = g_selectedReplayPath.has_value()
? std::string(g_selectedReplayPath->filename().native())
: g_activeReplayName;
auto fileHeader = CCLabelBMFont::create(("Active Replay: " + displayPath).c_str(), "bigFont.fnt");
fileHeader->setColor(ccc3(20, 20, 20));
fileHeader->setScale(0.30f);
fileHeader->setPosition({281.f, r1});
m_contentLayer->addChild(fileHeader);
addActionButton(menu, "Pick .gdr2 File (iOS)", {col1, r2}, menu_selector(MiniBotStudioPopup::onPickGdr2File), 152.f, ccc3(25, 95, 175));
addActionButton(menu, "Reload Selected", {col2, r2}, menu_selector(MiniBotStudioPopup::onQuickLoad));
auto nameInput = TextInput::create(190.f, "Replay filename...", "chatFont.fnt");
nameInput->setString(g_activeReplayName);
nameInput->setPosition({218.f, r3});
nameInput->setCallback([](const std::string& str) {
if (!str.empty()) {
g_activeReplayName = str;
if (g_activeReplayName.find('.') == std::string::npos) {
g_activeReplayName += ".gdr2";
}
g_selectedReplayPath = std::nullopt;
}
});
m_contentLayer->addChild(nameInput);
addActionButton(menu, "Save As .gdr2", {376.f, r3}, menu_selector(MiniBotStudioPopup::onQuickSave), 115.f);
addActionButton(menu, "Reset to Eclipse Dir", {col1, r4}, menu_selector(MiniBotStudioPopup::onResetEclipseDir));
addActionButton(menu, "Delete Replay File", {col2, r4}, menu_selector(MiniBotStudioPopup::onDeleteSelected), 152.f, ccc3(155, 35, 35));
}
else if (m_tab == 2) {
auto spTitle = CCLabelBMFont::create("Custom Speedhack Multiplier", "bigFont.fnt");
spTitle->setColor(ccc3(20, 20, 20));
spTitle->setScale(0.32f);
spTitle->setPosition({281.f, r1 + 4.f});
m_contentLayer->addChild(spTitle);
char buf[64];
std::snprintf(buf, sizeof(buf), "%.12g", g_speed);
auto input = TextInput::create(205.f, "Speed...", "chatFont.fnt");
input->setString(buf);
input->setCommonFilter(CommonFilter::Float);
input->setPosition({226.f, r2});
input->setCallback([](const std::string& str) {
if (str.empty()) return;
char* end = nullptr;
double val = std::strtod(str.c_str(), &end);
if (end != str.c_str() && std::isfinite(val)) {
g_speed = std::clamp(val, 0.0000000000000000001, 700000000.0);
}
});
m_contentLayer->addChild(input);
addActionButton(menu, "Reset 1.0x", {385.f, r2}, menu_selector(MiniBotStudioPopup::onResetSpeed), 102.f);
addToggleCard(menu, "Frame Stepper", g_frameStepActive, {col1, r3}, menu_selector(MiniBotStudioPopup::onFrameStepToggle));
addActionButton(menu, "Step +1 Physics Tick", {col2, r3}, menu_selector(MiniBotStudioPopup::onStepTick));
addToggleCard(menu, "Lock 240Hz Step", g_lock240Hz, {col1, r4}, menu_selector(MiniBotStudioPopup::onLock240));
addToggleCard(menu, "Custom Gravity", g_customGravity, {col2, r4}, menu_selector(MiniBotStudioPopup::onCustomGravity));
auto gravLbl = CCLabelBMFont::create("Gravity Scale:", "bigFont.fnt");
gravLbl->setColor(ccc3(20, 20, 20));
gravLbl->setScale(0.28f);
gravLbl->setPosition({175.f, r5});
m_contentLayer->addChild(gravLbl);
auto gravSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onGravitySlider), 0.65f);
gravSlider->setValue(std::clamp((g_gravityScale - 0.2f) / 2.8f, 0.f, 1.f));
gravSlider->setPosition({315.f, r5});
m_contentLayer->addChild(gravSlider);
addToggleCard(menu, "No Mirror Portal", g_noMirror, {col1, r6}, menu_selector(MiniBotStudioPopup::onNoMirror));
addActionButton(menu, "Reset Physics", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetPhysics));
}
else if (m_tab == 3) {
addToggleCard(menu, "Noclip", g_noclip, {col1, r1}, menu_selector(MiniBotStudioPopup::onNoclip));
addToggleCard(menu, "No Spikes", g_noSpikes, {col2, r1}, menu_selector(MiniBotStudioPopup::onNoSpikes));
addToggleCard(menu, "No Solids", g_noSolids, {col1, r2}, menu_selector(MiniBotStudioPopup::onNoSolids));
addToggleCard(menu, "Jump Hack", g_jumpHack, {col2, r2}, menu_selector(MiniBotStudioPopup::onJumpHack));
addToggleCard(menu, "Freeze Player", g_freezePlayer, {col1, r3}, menu_selector(MiniBotStudioPopup::onFreeze));
addToggleCard(menu, "Safe Mode", g_safeMode, {col2, r3}, menu_selector(MiniBotStudioPopup::onSafeMode));
addToggleCard(menu, "No Death Effect", g_noDeathEffect, {col1, r4}, menu_selector(MiniBotStudioPopup::onNoDeathEffect));
addToggleCard(menu, "Instant Respawn", g_instantRespawn, {col2, r4}, menu_selector(MiniBotStudioPopup::onInstantRespawn));
addToggleCard(menu, "Auto Practice", g_autoPractice, {col1, r5}, menu_selector(MiniBotStudioPopup::onAutoPractice));
addToggleCard(menu, "Unlock All Icons", g_unlockIcons, {col2, r5}, menu_selector(MiniBotStudioPopup::onUnlockIcons));
addActionButton(menu, "Instant Complete", {col1, r6}, menu_selector(MiniBotStudioPopup::onInstantComplete), 152.f, ccc3(30, 125, 65));
addActionButton(menu, "Reset Noclip Acc", {col2, r6}, menu_selector(MiniBotStudioPopup::onResetAcc));
}
else if (m_tab == 4) {
addToggleCard(menu, "Layout Mode", g_layoutMode, {col1, r1}, menu_selector(MiniBotStudioPopup::onLayoutMode));
addToggleCard(menu, "No Pulse", g_noPulse, {col2, r1}, menu_selector(MiniBotStudioPopup::onNoPulse));
addToggleCard(menu, "No Glow", g_noGlow, {col1, r2}, menu_selector(MiniBotStudioPopup::onNoGlow));
addToggleCard(menu, "No Wave Pulse", g_noWavePulse, {col2, r2}, menu_selector(MiniBotStudioPopup::onNoWavePulse));
addToggleCard(menu, "Solid Wave Trail", g_solidWaveTrail, {col1, r3}, menu_selector(MiniBotStudioPopup::onSolidWave));
addToggleCard(menu, "Hide Player Trail", g_hideTrail, {col2, r3}, menu_selector(MiniBotStudioPopup::onHideTrail));
addToggleCard(menu, "Hide Attempts", g_hideAttempts, {col1, r4}, menu_selector(MiniBotStudioPopup::onHideAttempts));
addActionButton(menu, "Reset Visuals", {col2, r4}, menu_selector(MiniBotStudioPopup::onResetVisuals));
auto waveLbl = CCLabelBMFont::create("Wave Trail Size:", "bigFont.fnt");
waveLbl->setColor(ccc3(20, 20, 20));
waveLbl->setScale(0.28f);
waveLbl->setPosition({175.f, r5});
m_contentLayer->addChild(waveLbl);
auto waveSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onWaveSlider), 0.65f);
waveSlider->setValue(std::clamp(g_waveTrailSize / 3.0f, 0.f, 1.f));
waveSlider->setPosition({315.f, r5});
m_contentLayer->addChild(waveSlider);
}
else if (m_tab == 5) {
addToggleCard(menu, "Enable Top HUD", g_showHud, {col1, r1}, menu_selector(MiniBotStudioPopup::onShowHud));
addToggleCard(menu, "Show CPS", g_hudCps, {col2, r1}, menu_selector(MiniBotStudioPopup::onHudCps));
addToggleCard(menu, "Show Noclip Acc", g_hudAcc, {col1, r2}, menu_selector(MiniBotStudioPopup::onHudAcc));
addToggleCard(menu, "Show Tick/Frame", g_hudTick, {col2, r2}, menu_selector(MiniBotStudioPopup::onHudTick));
addToggleCard(menu, "Show Speed", g_hudSpeed, {col1, r3}, menu_selector(MiniBotStudioPopup::onHudSpeed));
addActionButton(menu, "Reset HUD Defaults", {col2, r3}, menu_selector(MiniBotStudioPopup::onResetHud));
auto scaleLbl = CCLabelBMFont::create("HUD Scale:", "bigFont.fnt");
scaleLbl->setColor(ccc3(20, 20, 20));
scaleLbl->setScale(0.28f);
scaleLbl->setPosition({175.f, r4});
m_contentLayer->addChild(scaleLbl);
auto scaleSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onHudScaleSlider), 0.65f);
scaleSlider->setValue(std::clamp((g_hudScale - 0.3f) / 0.9f, 0.f, 1.f));
scaleSlider->setPosition({315.f, r4});
m_contentLayer->addChild(scaleSlider);
auto opLbl = CCLabelBMFont::create("HUD Opacity:", "bigFont.fnt");
opLbl->setColor(ccc3(20, 20, 20));
opLbl->setScale(0.28f);
opLbl->setPosition({175.f, r5});
m_contentLayer->addChild(opLbl);
auto opSlider = Slider::create(this, menu_selector(MiniBotStudioPopup::onHudOpacitySlider), 0.65f);
opSlider->setValue(static_cast(g_hudOpacity) / 255.0f);
opSlider->setPosition({315.f, r5});
m_contentLayer->addChild(opSlider);
}
}
void update(float) override {
if (!m_footerLabel) return;
char buf[160];
std::snprintf(
buf, sizeof(buf),
"Tick: %d | Inputs: %zu | CPS: %d | Acc: %.2f%% | Speed: %.6gx",
g_currentFrame, g_macro.size(), getCurrentCPS(), getNoclipAccuracy(), g_speed
);
m_footerLabel->setString(buf);
}
void onTab(CCObject* s) { m_tab = s->getTag(); rebuildUI(); }
void onCycleMode(CCObject*) {
if (g_mode == BotMode::Disabled) g_mode = BotMode::Record;
else if (g_mode == BotMode::Record) g_mode = BotMode::Playback;
else g_mode = BotMode::Disabled;
rebuildUI();
}
void onClearBot(CCObject*) {
g_macro.clear();
g_checkpoints.clear();
g_currentFrame = 0;
g_playbackIndex = 0;
rebuildUI();
}
void onPracticeFix(CCObject*) { g_practiceFix = !g_practiceFix; rebuildUI(); }
void onIgnoreInput(CCObject*) { g_ignoreInput = !g_ignoreInput; rebuildUI(); }
void onAutoSaveWin(CCObject*) { g_autoSaveWin = !g_autoSaveWin; rebuildUI(); }
void onStopOnDeath(CCObject*) { g_stopOnDeath = !g_stopOnDeath; rebuildUI(); }
void onDualSync(CCObject*) { g_dualSync = !g_dualSync; rebuildUI(); }
void onReleaseFix(CCObject*) { g_releaseFix = !g_releaseFix; rebuildUI(); }
void onQuickSave(CCObject*) {
auto path = getCurrentReplayFullPath();
saveReplayFile(path);
FLAlertLayer::create("MiniBot", "Saved .gdr2 replay!", "OK")->show();
}
void onQuickLoad(CCObject*) {
auto path = getCurrentReplayFullPath();
if (loadReplayFile(path)) {
rebuildUI();
FLAlertLayer::create("MiniBot", "Loaded .gdr2 replay!", "OK")->show();
} else {
FLAlertLayer::create("MiniBot", "Failed to open .gdr2 file.", "OK")->show();
}
}
void onTrimTail(CCObject*) {
if (g_macro.size() > 10) g_macro.resize(g_macro.size() - 10);
else g_macro.clear();
rebuildUI();
}
void onResetFrame(CCObject*) { g_currentFrame = 0; g_playbackIndex = 0; rebuildUI(); }
void onPickGdr2File(CCObject*) {
geode::utils::file::FilePickOptions opts;
opts.defaultPath = getEclipseReplaysDir();
opts.filters = {{"GD Replay (.gdr2)", {".gdr2", ".gdr", "*.mbot"}}};
geode::async::runtime().spawn(opts -> arc::Future<> {
auto res = co_await geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, opts);
if (res.isOk() && res.unwrap().has_value()) {
auto picked = res.unwrap().value();
g_selectedReplayPath = picked;
g_activeReplayName = std::string(picked.filename().native());
if (loadReplayFile(picked)) {
if (g_activePopup) g_activePopup->rebuildUI();
FLAlertLayer::create("MiniBot", ("Loaded: " + g_activeReplayName).c_str(), "OK")->show();
}
}
});
}
void onResetEclipseDir(CCObject*) {
g_selectedReplayPath = std::nullopt;
g_activeReplayName = "macro.gdr2";
rebuildUI();
}
void onDeleteSelected(CCObject*) {
auto path = getCurrentReplayFullPath();
std::string pathStr(path.native());
if (std::remove(pathStr.c_str()) == 0) {
g_selectedReplayPath = std::nullopt;
rebuildUI();
FLAlertLayer::create("MiniBot", "Deleted replay file.", "OK")->show();
}
}
void onResetSpeed(CCObject*) { g_speed = 1.0; rebuildUI(); }
void onFrameStepToggle(CCObject*) { g_frameStepActive = !g_frameStepActive; rebuildUI(); }
void onStepTick(CCObject*) {
g_frameStepActive = true;
g_frameStepPending = true;
if (auto pl = PlayLayer::get()) pl->resume();
this->onClose(nullptr);
}
void onLock240(CCObject*) { g_lock240Hz = !g_lock240Hz; rebuildUI(); }
void onCustomGravity(CCObject*) { g_customGravity = !g_customGravity; rebuildUI(); }
void onGravitySlider(CCObject* s) {
auto slider = static_cast<SliderThumb*>(s);
g_gravityScale = 0.2f + slider->getValue() * 2.8f;
}
void onNoMirror(CCObject*) { g_noMirror = !g_noMirror; rebuildUI(); }
void onResetPhysics(CCObject*) {
g_speed = 1.0;
g_gravityScale = 1.0f;
g_customGravity = false;
g_lock240Hz = false;
g_frameStepActive = false;
rebuildUI();
}
void onNoclip(CCObject*) { g_noclip = !g_noclip; rebuildUI(); }
void onNoSpikes(CCObject*) { g_noSpikes = !g_noSpikes; rebuildUI(); }
void onNoSolids(CCObject*) { g_noSolids = !g_noSolids; rebuildUI(); }
void onJumpHack(CCObject*) { g_jumpHack = !g_jumpHack; rebuildUI(); }
void onFreeze(CCObject*) { g_freezePlayer = !g_freezePlayer; rebuildUI(); }
void onSafeMode(CCObject*) { g_safeMode = !g_safeMode; rebuildUI(); }
void onNoDeathEffect(CCObject*) { g_noDeathEffect = !g_noDeathEffect; rebuildUI(); }
void onInstantRespawn(CCObject*) { g_instantRespawn = !g_instantRespawn; rebuildUI(); }
void onAutoPractice(CCObject*) { g_autoPractice = !g_autoPractice; rebuildUI(); }
void onUnlockIcons(CCObject*) { g_unlockIcons = !g_unlockIcons; rebuildUI(); }
void onInstantComplete(CCObject*) {
if (auto pl = PlayLayer::get()) {
this->onClose(nullptr);
pl->playEndAnimationToPos({0.f, 0.f});
}
}
void onResetAcc(CCObject*) { g_noclipTotalTicks = 0; g_noclipDeathTicks = 0; rebuildUI(); }
void onLayoutMode(CCObject*) { g_layoutMode = !g_layoutMode; rebuildUI(); }
void onNoPulse(CCObject*) { g_noPulse = !g_noPulse; rebuildUI(); }
void onNoGlow(CCObject*) { g_noGlow = !g_noGlow; rebuildUI(); }
void onNoWavePulse(CCObject*) { g_noWavePulse = !g_noWavePulse; rebuildUI(); }
void onSolidWave(CCObject*) { g_solidWaveTrail = !g_solidWaveTrail; rebuildUI(); }
void onHideTrail(CCObject*) { g_hideTrail = !g_hideTrail; rebuildUI(); }
void onHideAttempts(CCObject*) { g_hideAttempts = !g_hideAttempts; rebuildUI(); }
void onWaveSlider(CCObject* s) {
auto slider = static_cast<SliderThumb*>(s);
g_waveTrailSize = slider->getValue() * 3.0f;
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
rebuildUI();
}
void onShowHud(CCObject*) { g_showHud = !g_showHud; rebuildUI(); }
void onHudCps(CCObject*) { g_hudCps = !g_hudCps; rebuildUI(); }
void onHudAcc(CCObject*) { g_hudAcc = !g_hudAcc; rebuildUI(); }
void onHudTick(CCObject*) { g_hudTick = !g_hudTick; rebuildUI(); }
void onHudSpeed(CCObject*) { g_hudSpeed = !g_hudSpeed; rebuildUI(); }
void onHudScaleSlider(CCObject* s) {
auto slider = static_cast<SliderThumb*>(s);
g_hudScale = 0.3f + slider->getValue() * 0.9f;
}
void onHudOpacitySlider(CCObject* s) {
auto slider = static_cast<SliderThumb*>(s);
g_hudOpacity = static_cast(slider->getValue() * 255.0f);
}
void onResetHud(CCObject*) {
g_showHud = true;
g_hudCps = true;
g_hudAcc = true;
g_hudTick = false;
g_hudSpeed = false;
g_hudScale = 0.62f;
g_hudOpacity = 255;
rebuildUI();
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
static void toggleMiniBotStudio() {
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
toggleMiniBotStudio();
return true;
}
return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);
}
};
class $modify(BotScheduler, CCScheduler) {
void update(float dt) {
g_sessionClock += static_cast(dt);
if (g_frameStepActive) {
if (g_frameStepPending) {
g_frameStepPending = false;
CCScheduler::update(1.0f / 240.0f);
}
return;
}
double baseDt = g_lock240Hz ? (1.0 / 240.0) : static_cast(dt);
double effectiveDt = baseDt * g_speed;
if (effectiveDt > 0.25) effectiveDt = 0.25;
CCScheduler::update(static_cast(effectiveDt));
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
if (g_dualSync) {
GJBaseGameLayer::handleButton(action.push, action.button, !action.player1);
}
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
auto win = CCDirector::sharedDirector()->getWinSize();
m_fields->m_hudLabel = CCLabelBMFont::create("", "chatFont.fnt");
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
if (m_player1 && m_player1->m_regularTrail) {
m_player1->m_regularTrail->setVisible(!g_hideTrail);
}
if (m_fields->m_hudLabel) {
m_fields->m_hudLabel->setVisible(g_showHud);
m_fields->m_hudLabel->setScale(g_hudScale);
m_fields->m_hudLabel->setOpacity(static_cast(g_hudOpacity));
if (g_showHud) {
std::string hudStr;
if (g_hudCps) {
hudStr += "CPS: " + std::to_string(getCurrentCPS()) + "  ";
}
if (g_hudAcc) {
char accBuf[32];
std::snprintf(accBuf, sizeof(accBuf), "Acc: %.2f%%  ", getNoclipAccuracy());
hudStr += accBuf;
}
if (g_hudTick) {
hudStr += "Tick: " + std::to_string(g_currentFrame) + "  ";
}
if (g_hudSpeed) {
char spBuf[32];
std::snprintf(spBuf, sizeof(spBuf), "%.4gx", g_speed);
hudStr += spBuf;
}
m_fields->m_hudLabel->setString(hudStr.c_str());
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
if (g_releaseFix) {
g_macro.push_back({g_currentFrame, 1, false, true});
g_macro.push_back({g_currentFrame, 1, false, false});
}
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
saveReplayFile(getCurrentReplayFullPath());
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
toggleMiniBotStudio();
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
toggleMiniBotStudio();
}
};
