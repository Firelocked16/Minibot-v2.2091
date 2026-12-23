
// MiniBot Studio — Geode 6.1.0 / Geometry Dash 2.2091
// Complete single-file source (src/main.cpp)

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/GameStatsManager.hpp>  
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace geode::prelude;

namespace minibot {

enum class BotMode : int {
    Disabled = 0,
    Record   = 1,
    Playback = 2
};

enum class StudioCategory : int {
    General  = 0,
    Macros   = 1,
    Physics  = 2,
    Assists  = 3,
    Visuals  = 4,
    Replays  = 5
};

struct MacroAction {
    uint32_t tick = 0;
    uint8_t button = 1; // 1 = Jump, 2 = Left, 3 = Right
    bool down = false;
    bool player2 = false;
    float x = 0.f;
    float y = 0.f;
    double yVel = 0.0;
};

struct ReplayMetadata {
    std::string levelName = "Unknown Level";
    std::string author = "MiniBot Studio";
    uint32_t levelId = 0;
    float tps = 240.f;
    uint32_t totalTicks = 0;
    std::vector<MacroAction> actions;
};

struct CheckpointSnapshot {
    uint32_t tick = 0;
    size_t actionCount = 0;
};

struct StudioState {
    BotMode mode = BotMode::Disabled;
    StudioCategory activeCategory = StudioCategory::General;

    // Global & Physics
    float speedhack = 1.0f;
    bool frameStepperEnabled = false;
    bool stepPending = false;
    bool lock240Tps = false;
    bool isBotInjecting = false;
    bool physicsBypass = false;
    float physicsTps = 360.0f;
    bool noMirrorPortal = false;
    bool freezePlayer = false;
    uint32_t currentTick = 0;
    size_t playbackCursor = 0;

    // Player & Level
    bool noclip = false;
    bool noSpikes = false;
    bool noSolids = false;
    bool jumpHack = false;
    bool safeMode = true;
    bool autoSafeMode = true;
    bool practiceFix = true;
    bool ignoreInputOnPlayback = true;
    bool autoSaveOnWin = false;
    bool stopOnDeath = false;
    bool noDeathEffect = false;
    bool instantRespawn = false;
    bool autoPractice = false;

    // Visuals & Bypass
    bool layoutMode = false;
    bool noPulse = false;
    bool noGlow = false;
    bool noWavePulse = false;
    bool solidWaveTrail = false;
    bool hideTrail = false;
    bool hideAttempts = false;
    bool showHitboxes = false;
    bool trajectoryPreview = false;
    bool unlockAllIcons = false;

    // Labels / HUD Telemetry
    bool showHud = true;
    bool hudShowCps = true;
    bool hudShowAcc = true;
    bool hudShowTick = false;
    bool hudShowSpeed = false;
    uint64_t totalFrameTicks = 0;
    uint64_t collisionFrameTicks = 0;
    std::deque<double> clickTimestamps;
    std::vector<CheckpointSnapshot> checkpoints;

    // Active Replay
    ReplayMetadata replay;
    std::string activeReplayFile = "autosave.gdr2";
    std::string statusBanner = "Eclipse + MiniBot Studio Ready";

    void resetTelemetry() {
        totalFrameTicks = 0;
        collisionFrameTicks = 0;
        clickTimestamps.clear();
    }

    float noclipAccuracy() const {
        if (totalFrameTicks == 0) return 100.0f;
        double clean = static_cast<double>(totalFrameTicks - collisionFrameTicks);
        return static_cast<float>(std::clamp((clean / static_cast<double>(totalFrameTicks)) * 100.0, 0.0, 100.0));
    }

    float liveCps(double nowSec) {
        while (!clickTimestamps.empty() && (nowSec - clickTimestamps.front()) > 1.0) {
            clickTimestamps.pop_front();
        }
        return static_cast<float>(clickTimestamps.size());
    }
};

static StudioState g_state;

// Safe helper unwrapping std::optional<asp::fs::PathView> cleanly for Geode 6.1.0
inline std::string pathFilenameString(asp::fs::Path const& path) {
    std::optional<asp::fs::PathView> nameOpt = path.filename();
    if (!nameOpt.has_value()) {
        return std::string{};
    }
    return std::string(nameOpt->native());
}

inline asp::fs::Path getReplaysDirectory() {
    asp::fs::Path dir = Mod::get()->getSaveDir() / "replays";
    (void)geode::utils::file::createDirectoryAll(dir);
    asp::fs::Path placeholder = dir / "autosave.gdr2";
         if (!std::ifstream(placeholder.native()).good()) {
        std::ofstream out(placeholder.native(), std::ios::binary);
        if (out.is_open()) {
            const char emptyHeader[26] = {'G', 'D', 'R', '2', 2, 0};
            out.write(emptyHeader, sizeof(emptyHeader));
        }
    }
    return dir;
}


// Eclipse .gdr2 binary serialization & deserialization
class Gdr2Codec {
public:
    static constexpr char kMagic[4] = {'G', 'D', 'R', '2'};
    static constexpr uint16_t kFormatVersion = 2;

    static bool saveToFile(asp::fs::Path const& targetPath, ReplayMetadata const& meta) {
                if (auto p = targetPath.parent(); p.has_value()) (void)geode::utils::file::createDirectoryAll(*p);
        std::ofstream out(targetPath.native(), std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;

        out.write(kMagic, 4);
        writeU16(out, kFormatVersion);
        writeString(out, meta.levelName);
        writeString(out, meta.author);
        writeU32(out, meta.levelId);
        writeF32(out, meta.tps);
        writeU32(out, meta.totalTicks);

        uint32_t count = static_cast<uint32_t>(meta.actions.size());
        writeU32(out, count);
        for (auto const& act : meta.actions) {
            writeU32(out, act.tick);
            out.put(static_cast<char>(act.button));
            out.put(act.down ? 1 : 0);
            out.put(act.player2 ? 1 : 0);
            writeF32(out, act.x);
            writeF32(out, act.y);
            writeF64(out, act.yVel);
        }
        return out.good();
    }

    static std::optional<ReplayMetadata> loadFromFile(asp::fs::Path const& sourcePath) {
        std::ifstream in(sourcePath.native(), std::ios::binary);
        if (!in.is_open()) return std::nullopt;

        char magic[4] = {0};
        in.read(magic, 4);
        if (std::memcmp(magic, kMagic, 4) != 0) return std::nullopt;

        uint16_t version = readU16(in);
        if (version == 0 || version > kFormatVersion) return std::nullopt;

        ReplayMetadata meta;
        meta.levelName = readString(in);
        meta.author = readString(in);
        meta.levelId = readU32(in);
        meta.tps = readF32(in);
        meta.totalTicks = readU32(in);

        uint32_t count = readU32(in);
        if (count > 2000000) return std::nullopt;
        meta.actions.reserve(count);

        for (uint32_t i = 0; i < count; ++i) {
            MacroAction act;
            act.tick = readU32(in);
            act.button = static_cast<uint8_t>(in.get());
            act.down = (in.get() != 0);
            act.player2 = (in.get() != 0);
            act.x = readF32(in);
            act.y = readF32(in);
            act.yVel = readF64(in);
            if (!in.good()) return std::nullopt;
            meta.actions.push_back(act);
        }
        return meta;
    }

private:
    static void writeU16(std::ofstream& s, uint16_t v) { s.write(reinterpret_cast<char const*>(&v), sizeof(v)); }
    static void writeU32(std::ofstream& s, uint32_t v) { s.write(reinterpret_cast<char const*>(&v), sizeof(v)); }
    static void writeF32(std::ofstream& s, float v)    { s.write(reinterpret_cast<char const*>(&v), sizeof(v)); }
    static void writeF64(std::ofstream& s, double v)   { s.write(reinterpret_cast<char const*>(&v), sizeof(v)); }

    static uint16_t readU16(std::ifstream& s) { uint16_t v = 0; s.read(reinterpret_cast<char*>(&v), sizeof(v)); return v; }
    static uint32_t readU32(std::ifstream& s) { uint32_t v = 0; s.read(reinterpret_cast<char*>(&v), sizeof(v)); return v; }
    static float readF32(std::ifstream& s)    { float v = 0.f;  s.read(reinterpret_cast<char*>(&v), sizeof(v)); return v; }
    static double readF64(std::ifstream& s)   { double v = 0.0; s.read(reinterpret_cast<char*>(&v), sizeof(v)); return v; }

    static void writeString(std::ofstream& s, std::string_view sv) {
        uint32_t len = static_cast<uint32_t>(sv.size());
        writeU32(s, len);
        if (len > 0) s.write(sv.data(), len);
    }

    static std::string readString(std::ifstream& s) {
        uint32_t len = readU32(s);
        if (len > 65536) return {};
        std::string out(len, '\0');
        if (len > 0) s.read(out.data(), len);
        return out;
    }
};

// 6-Category MiniBot Studio Modal (Geode 6.1.0 Popup::init)
class MiniBotStudioPopup : public geode::Popup {
protected:
    CCNode* m_contentLayer = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    TextInput* m_speedInput = nullptr;
    std::vector<CCMenuItemSpriteExtra*> m_tabButtons;

    bool init() override {
        if (!Popup::init(440.f, 286.f)) return false;

        this->setTitle("MiniBot Studio");
        auto winSize = m_mainLayer->getContentSize();

        // Category sidebar backdrop
        auto sidebarBg = CCLayerColor::create({18, 20, 26, 220}, 112.f, 210.f);
        sidebarBg->setPosition({14.f, 34.f});
        m_mainLayer->addChild(sidebarBg);

        // Main page panel backdrop
        auto pageBg = CCLayerColor::create({24, 27, 34, 210}, 292.f, 210.f);
        pageBg->setPosition({134.f, 34.f});
        m_mainLayer->addChild(pageBg);

        auto tabMenu = CCMenu::create();
        tabMenu->setPosition({70.f, 224.f});
        m_mainLayer->addChild(tabMenu);

        static constexpr const char* kCategories[6] = {
            "General", "Macros", "Physics", "Assists", "Visuals", "Replays"
        };

        for (int i = 0; i < 6; ++i) {
            auto lbl = CCLabelBMFont::create(kCategories[i], "bigFont.fnt");
            lbl->setScale(0.42f);
            auto btn = CCMenuItemSpriteExtra::create(
                lbl, this, menu_selector(MiniBotStudioPopup::onSelectCategory)
            );
            btn->setTag(i);
            btn->setPosition({0.f, -i * 32.f});
            tabMenu->addChild(btn);
            m_tabButtons.push_back(btn);
        }

        m_contentLayer = CCNode::create();
        m_contentLayer->setPosition({134.f, 34.f});
        m_mainLayer->addChild(m_contentLayer);

        m_statusLabel = CCLabelBMFont::create(g_state.statusBanner.c_str(), "chatFont.fnt");
        m_statusLabel->setScale(0.62f);
        m_statusLabel->setAnchorPoint({0.f, 0.5f});
        m_statusLabel->setPosition({16.f, 18.f});
        m_mainLayer->addChild(m_statusLabel);

        rebuildCategoryView();
        return true;
    }

    void onSelectCategory(CCObject* sender) {
        g_state.activeCategory = static_cast<StudioCategory>(sender->getTag());
        rebuildCategoryView();
    }

    void refreshStatus(std::string const& msg) {
        g_state.statusBanner = msg;
        if (m_statusLabel) {
            m_statusLabel->setString(msg.c_str());
        }
    }

    void addToggleRow(CCMenu* menu, char const* title, float y, bool value, SEL_MenuHandler cb) {
        auto label = CCLabelBMFont::create(title, "bigFont.fnt");
        label->setScale(0.38f);
        label->setAnchorPoint({0.f, 0.5f});
        label->setPosition({14.f, y});
        m_contentLayer->addChild(label);

        auto toggler = CCMenuItemToggler::createWithStandardSprites(
            this, cb, 0.65f
        );
        toggler->toggle(value);
        toggler->setPosition({262.f, y});
        menu->addChild(toggler);
    }


            void addBindToggle(CCMenu* menu, char const* title, float y, bool* target) {
        auto label = CCLabelBMFont::create(title, "bigFont.fnt");
        label->setScale(0.38f);
        label->setAnchorPoint({0.f, 0.5f});
        label->setPosition({14.f, y});
        m_contentLayer->addChild(label);

        auto toggler = CCMenuItemToggler::createWithStandardSprites(
            this, menu_selector(MiniBotStudioPopup::onGenericToggle), 0.65f
        );
        toggler->toggle(*target);
        toggler->setUserData(target);
        toggler->setPosition({262.f, y});
        menu->addChild(toggler);
    }

    void onGenericToggle(CCObject* sender) {
        if (auto* ptr = static_cast<bool*>(static_cast<CCNode*>(sender)->getUserData())) {
            *ptr = !*ptr;
        }
    }

    void rebuildCategoryView() {
        m_contentLayer->removeAllChildrenWithCleanup(true);
        for (size_t i = 0; i < m_tabButtons.size(); ++i) {
            bool active = (static_cast<int>(g_state.activeCategory) == static_cast<int>(i));
            m_tabButtons[i]->setColor(active ? ccColor3B{255, 255, 255} : ccColor3B{145, 152, 168});
        }

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_contentLayer->addChild(menu);

        switch (g_state.activeCategory) {
                        case StudioCategory::General: {
                const char* modeLabel = (g_state.mode == BotMode::Record) ? "Mode: RECORD" :
                                        (g_state.mode == BotMode::Playback) ? "Mode: PLAYBACK" : "Mode: DISABLED";
                addActionButton(menu, modeLabel, 146.f, 188.f, menu_selector(MiniBotStudioPopup::onCycleBotMode));

                if (g_state.mode == BotMode::Record) {
                    addActionButton(menu, "New .gdr2", 76.f, 152.f, menu_selector(MiniBotStudioPopup::onNewMacro));
                    addActionButton(menu, "Save .gdr2", 214.f, 152.f, menu_selector(MiniBotStudioPopup::onSaveReplay));
                } else if (g_state.mode == BotMode::Playback) {
                    addActionButton(menu, "New", 54.f, 152.f, menu_selector(MiniBotStudioPopup::onNewMacro));
                    addActionButton(menu, "Save", 146.f, 152.f, menu_selector(MiniBotStudioPopup::onSaveReplay));
                    addActionButton(menu, "Load .gdr2", 238.f, 152.f, menu_selector(MiniBotStudioPopup::onImportReplay));
                }

                addBindToggle(menu, "Ignore Input on Playback", 116.f, &g_state.ignoreInputOnPlayback);
                addBindToggle(menu, "Auto-Save Replay on Win", 88.f, &g_state.autoSaveOnWin);
                addBindToggle(menu, "Stop Recording on Death", 60.f, &g_state.stopOnDeath);
                addBindToggle(menu, "Auto Safe Mode", 32.f, &g_state.autoSafeMode);
                break;
            }
            case StudioCategory::Macros: {
                auto info = CCLabelBMFont::create(
                    fmt::format("File: {} ({} inputs)", g_state.activeReplayFile, g_state.replay.actions.size()).c_str(), "chatFont.fnt"
                );
                info->setScale(0.68f);
                info->setAnchorPoint({0.f, 0.5f});
                info->setPosition({14.f, 188.f});
                m_contentLayer->addChild(info);

                addActionButton(menu, "New .gdr2", 76.f, 146.f, menu_selector(MiniBotStudioPopup::onNewMacro));
                addActionButton(menu, "Save .gdr2", 214.f, 146.f, menu_selector(MiniBotStudioPopup::onSaveReplay));
                addActionButton(menu, "Load .gdr2", 76.f, 104.f, menu_selector(MiniBotStudioPopup::onImportReplay));
                addActionButton(menu, "Trim Last 10", 214.f, 104.f, menu_selector(MiniBotStudioPopup::onTrimMacro));
                break;
            }
            case StudioCategory::Physics: {
                auto speedLbl = CCLabelBMFont::create("Speedhack Multiplier", "bigFont.fnt");
                speedLbl->setScale(0.36f);
                speedLbl->setAnchorPoint({0.f, 0.5f});
                speedLbl->setPosition({14.f, 188.f});
                m_contentLayer->addChild(speedLbl);

                m_speedInput = TextInput::create(86.f, "1.00");
                m_speedInput->setCommonFilter(CommonFilter::Float);
                m_speedInput->setString(fmt::format("{:.2f}", g_state.speedhack));
                m_speedInput->setPosition({234.f, 188.f});
                m_speedInput->setCallback([this](std::string const& text) {
                    if (auto parsed = geode::utils::numFromString<float>(text)) {
                        g_state.speedhack = std::clamp(*parsed, 0.0001f, 100.0f);
                        refreshStatus(fmt::format("Speedhack set to {:.4f}x", g_state.speedhack));
                    }
                });
                m_contentLayer->addChild(m_speedInput);

                addBindToggle(menu, "1-Tick Frame Stepper", 156.f, &g_state.frameStepperEnabled);
                addBindToggle(menu, "Lock 240Hz Physics Step", 128.f, &g_state.lock240Tps);
                addBindToggle(menu, "Freeze Player", 100.f, &g_state.freezePlayer);
                addActionButton(menu, "Advance +1 Tick", 146.f, 56.f, menu_selector(MiniBotStudioPopup::onStepTick));
                break;
            }
            case StudioCategory::Assists: {
                addBindToggle(menu, "Noclip", 190.f, &g_state.noclip);
                addBindToggle(menu, "No Spikes", 162.f, &g_state.noSpikes);
                addBindToggle(menu, "No Solids", 134.f, &g_state.noSolids);
                addBindToggle(menu, "Jump Hack", 106.f, &g_state.jumpHack);
                addBindToggle(menu, "Safe Mode", 78.f, &g_state.safeMode);
                addBindToggle(menu, "Practice Checkpoint Fix", 50.f, &g_state.practiceFix);
                addBindToggle(menu, "Instant Respawn", 22.f, &g_state.instantRespawn);
                break;
            }
            case StudioCategory::Visuals: {
                addBindToggle(menu, "Hide Attempts", 190.f, &g_state.hideAttempts);
                addBindToggle(menu, "Hide Player Trail", 162.f, &g_state.hideTrail);
                addBindToggle(menu, "Unlock All Icons", 134.f, &g_state.unlockAllIcons);
                addBindToggle(menu, "Auto Practice Mode", 106.f, &g_state.autoPractice);
                addBindToggle(menu, "Show Player Hitboxes", 78.f, &g_state.showHitboxes);
                addBindToggle(menu, "Trajectory Preview", 50.f, &g_state.trajectoryPreview);
                break;
            }
            case StudioCategory::Replays: {
                addBindToggle(menu, "Enable Top-Right HUD", 190.f, &g_state.showHud);
                addBindToggle(menu, "HUD: Live CPS", 162.f, &g_state.hudShowCps);
                addBindToggle(menu, "HUD: Noclip Accuracy", 134.f, &g_state.hudShowAcc);
                addBindToggle(menu, "HUD: Current Tick", 106.f, &g_state.hudShowTick);
                addBindToggle(menu, "HUD: Active Speed", 78.f, &g_state.hudShowSpeed);
                addActionButton(menu, "Instant Complete", 146.f, 36.f, menu_selector(MiniBotStudioPopup::onInstantComplete));
                break;
            }
        }
    }

    void addActionButton(CCMenu* menu, char const* text, float x, float y, SEL_MenuHandler cb) {
        auto spr = ButtonSprite::create(text, 110, true, "bigFont.fnt", "GJ_button_01.png", 26.f, 0.45f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
        btn->setPosition({x, y});
        menu->addChild(btn);
    }

    void onToggleRecord(CCObject*) {
        g_state.mode = (g_state.mode == BotMode::Record) ? BotMode::Disabled : BotMode::Record;
        if (g_state.mode == BotMode::Record) { g_state.replay.actions.clear(); g_state.currentTick = 0; }
        rebuildCategoryView();
        refreshStatus(g_state.mode == BotMode::Record ? "Recording macro..." : "Recording stopped");
    }

    void onTogglePlayback(CCObject*) {
        g_state.mode = (g_state.mode == BotMode::Playback) ? BotMode::Disabled : BotMode::Playback;
        g_state.playbackCursor = 0;
        rebuildCategoryView();
        refreshStatus(g_state.mode == BotMode::Playback ? "Playback active" : "Playback stopped");
    }
    void onCycleBotMode(CCObject*) {
        if (g_state.mode == BotMode::Disabled) {
            g_state.mode = BotMode::Record;
            refreshStatus("Mode: RECORD (.gdr2)");
        } else if (g_state.mode == BotMode::Record) {
            g_state.mode = BotMode::Playback;
            g_state.playbackCursor = 0;
            refreshStatus("Mode: PLAYBACK (.gdr2)");
        } else {
            g_state.mode = BotMode::Disabled;
            refreshStatus("Mode: DISABLED");
        }
        rebuildCategoryView();
    }

    void onNewMacro(CCObject*) {
        g_state.replay.actions.clear();
        g_state.currentTick = 0;
        g_state.playbackCursor = 0;
        g_state.checkpoints.clear();
        std::time_t now = std::time(nullptr);
        g_state.activeReplayFile = fmt::format("macro_{}.gdr2", static_cast<long long>(now));
        rebuildCategoryView();
        refreshStatus(fmt::format("New macro: {}", g_state.activeReplayFile));
    }

    void onStepTick(CCObject*) {
        g_state.frameStepperEnabled = true;
        g_state.stepPending = true;
        refreshStatus(fmt::format("Stepped to tick {}", g_state.currentTick + 1));
    }

    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) { this->onClose(nullptr); pl->playEndAnimationToPos({0.f, 0.f}); }
    }

    void onTrimMacro(CCObject*) {
        if (g_state.replay.actions.size() > 10) g_state.replay.actions.resize(g_state.replay.actions.size() - 10);
        else g_state.replay.actions.clear();
        rebuildCategoryView();
        refreshStatus("Trimmed last 10 inputs");
    }


    void onClearMacro(CCObject*) {
        g_state.replay.actions.clear();
        g_state.playbackCursor = 0;
        rebuildCategoryView();
        refreshStatus("Macro cleared");
    }

    void onSaveReplay(CCObject*) {
        asp::fs::Path outPath = getReplaysDirectory() / g_state.activeReplayFile;
        if (Gdr2Codec::saveToFile(outPath, g_state.replay)) {
            refreshStatus(fmt::format("Saved {}", pathFilenameString(outPath)));
        } else {
            refreshStatus("Failed to write .gdr2 replay");
        }
    }

    void onImportReplay(CCObject*) {
        geode::utils::file::FilePickOptions options;
        options.defaultPath = getReplaysDirectory();
        options.filters.push_back({"Eclipse Replay (.gdr2)", {"*.gdr2"}});

        geode::async::spawn(
            geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, options),
            [this](geode::Result<std::optional<asp::fs::Path>> res) {
                if (res.isErr()) {
                    refreshStatus("File picker error");
                    return;
                }
                auto optPath = std::move(res).unwrap();
                if (!optPath.has_value()) {
                    refreshStatus("Import cancelled");
                    return;
                }
                asp::fs::Path selectedPath = std::move(*optPath);
                if (auto loaded = Gdr2Codec::loadFromFile(selectedPath)) {
                    g_state.replay = std::move(*loaded);
                    g_state.activeReplayFile = pathFilenameString(selectedPath);
                    g_state.playbackCursor = 0;
                    rebuildCategoryView();
                    refreshStatus(fmt::format("Loaded {} ({} inputs)", g_state.activeReplayFile, g_state.replay.actions.size()));
                } else {
                    refreshStatus("Invalid .gdr2 replay file");
                }
            }
        );
    }

    void onExportReplay(CCObject*) {
        geode::utils::file::FilePickOptions options;
        options.defaultPath = getReplaysDirectory() / g_state.activeReplayFile;
        options.filters.push_back({"Eclipse Replay (.gdr2)", {"*.gdr2"}});

        geode::async::spawn(
            geode::utils::file::pick(geode::utils::file::PickMode::SaveFile, options),
            [this](geode::Result<std::optional<asp::fs::Path>> res) {
                if (res.isErr()) {
                    refreshStatus("Export picker error");
                    return;
                }
                auto optPath = std::move(res).unwrap();
                if (!optPath.has_value()) {
                    refreshStatus("Export cancelled");
                    return;
                }
                asp::fs::Path destPath = std::move(*optPath);
                if (Gdr2Codec::saveToFile(destPath, g_state.replay)) {
                    g_state.activeReplayFile = pathFilenameString(destPath);
                    refreshStatus(fmt::format("Exported {}", g_state.activeReplayFile));
                } else {
                    refreshStatus("Failed to export .gdr2");
                }
            }
        );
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

// Minimalist Trigger: Solid White Circle + Centered Black Square
class StudioTriggerOverlay : public CCNode {
protected:
    bool init() override {
        if (!CCNode::init()) return false;

        constexpr float kRadius = 16.f;
        constexpr float kDiameter = kRadius * 2.f;
        constexpr float kSquareSize = 10.f;
        constexpr int kSegs = 48;

        auto draw = CCDrawNode::create();
        draw->setContentSize({kDiameter, kDiameter});

        CCPoint circleVerts[kSegs];
        for (int i = 0; i < kSegs; ++i) {
            float angle = (2.f * 3.14159265f * i) / kSegs;
            circleVerts[i] = CCPoint{
                kRadius + std::cos(angle) * kRadius,
                kRadius + std::sin(angle) * kRadius
            };
        }
        draw->drawPolygon(circleVerts, kSegs, {1.f, 1.f, 1.f, 0.96f}, 1.f, {0.1f, 0.1f, 0.1f, 0.9f});

        float halfSq = kSquareSize * 0.5f;
        CCPoint rectVerts[4] = {
            {kRadius - halfSq, kRadius - halfSq},
            {kRadius + halfSq, kRadius - halfSq},
            {kRadius + halfSq, kRadius + halfSq},
            {kRadius - halfSq, kRadius + halfSq}
        };
                draw->drawPolygon(rectVerts, 4, {0.f, 0.f, 0.f, 0.f}, 0.75f, {0.f, 0.f, 0.f, 1.f});

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        this->addChild(menu);

        auto btn = CCMenuItemSpriteExtra::create(
            draw, this, menu_selector(StudioTriggerOverlay::onOpenStudio)
        );
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        btn->setPosition({26.f, winSize.height - 26.f});
        menu->addChild(btn);

        return true;
    }

    void onOpenStudio(CCObject*) {
        if (auto existing = CCScene::get()->getChildByID("minibot-studio-popup")) {
            existing->removeFromParent();
            return;
        }
        if (auto pl = PlayLayer::get()) {
            pl->pauseGame(false);
        }
        if (auto popup = MiniBotStudioPopup::create()) {
            popup->setID("minibot-studio-popup");
            popup->show();
        }
    }

public:
    static StudioTriggerOverlay* create() {
        auto ret = new StudioTriggerOverlay();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};


} // namespace minibot

// CCScheduler hook for Speedhack & 1-Tick Frame Stepper
// CCScheduler hook for Speedhack, 240Hz Lock & 1-Tick Frame Stepper
class $modify(MiniBotSchedulerHook, cocos2d::CCScheduler) {
    void update(float dt) override {
        using namespace minibot;
        if (g_state.frameStepperEnabled) {
            if (!g_state.stepPending) {
                return;
            }
            g_state.stepPending = false;
            CCScheduler::update(1.0f / 240.0f);
            return;
        }
               float baseDt = g_state.physicsBypass ? (1.0f / g_state.physicsTps) : (g_state.lock240Tps ? (1.0f / 240.0f) : dt);
        CCScheduler::update(baseDt * g_state.speedhack);
    }
};

// Unlock All Icons bypass
class $modify(MiniBotStatsHook, GameStatsManager) {
    bool isItemUnlocked(UnlockType type, int key) {
        if (minibot::g_state.unlockAllIcons) return true;
        return GameStatsManager::isItemUnlocked(type, key);
    }
};

// PlayLayer hook for Eclipse Assists, Practice Fix, HUD Labels, Macro Playback & Trigger
class $modify(MiniBotPlayLayerHook, PlayLayer) {
    struct Fields {
        CCLabelBMFont* m_hudLabel = nullptr;
        bool m_collidedThisTick = false;
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;

        using namespace minibot;
        g_state.currentTick = 0;
        g_state.playbackCursor = 0;
        g_state.checkpoints.clear();
        g_state.resetTelemetry();

        if (g_state.autoPractice && !m_isPracticeMode) {
            this->togglePracticeMode(true);
        }

        if (level) {
            g_state.replay.levelName = level->m_levelName;
            g_state.replay.levelId = static_cast<uint32_t>(level->m_levelID.value());
        }

        auto trigger = StudioTriggerOverlay::create();
        trigger->setZOrder(1050);
        this->addChild(trigger);

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        m_fields->m_hudLabel = CCLabelBMFont::create("CPS: 0.0 | Acc: 100.00%", "chatFont.fnt");
        m_fields->m_hudLabel->setScale(0.65f);
        m_fields->m_hudLabel->setOpacity(210);
        m_fields->m_hudLabel->setAnchorPoint({1.f, 1.f});
        m_fields->m_hudLabel->setPosition({winSize.width - 12.f, winSize.height - 10.f});
        m_fields->m_hudLabel->setZOrder(1040);
        this->addChild(m_fields->m_hudLabel);

        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        using namespace minibot;
        ++g_state.currentTick;
        ++g_state.totalFrameTicks;
        if (m_fields->m_collidedThisTick) {
            ++g_state.collisionFrameTicks;
            m_fields->m_collidedThisTick = false;
        }

        if (m_attemptLabel) {
            m_attemptLabel->setVisible(!g_state.hideAttempts);
        }
        if (m_player1 && m_player1->m_regularTrail) {
            m_player1->m_regularTrail->setVisible(!g_state.hideTrail);
        }

        if (g_state.mode == BotMode::Playback) {
            auto const& actions = g_state.replay.actions;
            while (g_state.playbackCursor < actions.size() &&
                   actions[g_state.playbackCursor].tick <= g_state.currentTick) {
                auto const& act = actions[g_state.playbackCursor];
                                g_state.isBotInjecting = true;
                this->queueButton(act.button, act.down, act.player2, 0.0);
                g_state.isBotInjecting = false;
                ++g_state.playbackCursor;
            }
        }

        if (m_fields->m_hudLabel) {
            m_fields->m_hudLabel->setVisible(g_state.showHud);
            if (g_state.showHud) {
                using clock = std::chrono::steady_clock;
                double nowSec = std::chrono::duration<double>(clock::now().time_since_epoch()).count();
                std::string hud;
                if (g_state.hudShowCps) hud += fmt::format("CPS: {:.1f}  ", g_state.liveCps(nowSec));
                if (g_state.hudShowAcc) hud += fmt::format("Acc: {:.2f}%  ", g_state.noclipAccuracy());
                if (g_state.hudShowTick) hud += fmt::format("Tick: {}  ", g_state.currentTick);
                if (g_state.hudShowSpeed) hud += fmt::format("{:.2f}x", g_state.speedhack);
                m_fields->m_hudLabel->setString(hud.c_str());
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        using namespace minibot;
        m_fields->m_collidedThisTick = true;
        if (g_state.stopOnDeath && g_state.mode == BotMode::Record) {
            g_state.mode = BotMode::Disabled;
        }
        if (g_state.noclip) {
            return;
        }
        PlayLayer::destroyPlayer(player, obj);
        if (g_state.instantRespawn) {
            this->resetLevel();
        }
    }

    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        using namespace minibot;
        g_state.checkpoints.push_back({g_state.currentTick, g_state.replay.actions.size()});
    }

    void removeCheckpoint(bool first) {
        PlayLayer::removeCheckpoint(first);
        using namespace minibot;
        if (!g_state.checkpoints.empty()) {
            g_state.checkpoints.pop_back();
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        using namespace minibot;
        g_state.resetTelemetry();

        if (g_state.practiceFix && m_isPracticeMode && !g_state.checkpoints.empty()) {
            auto const& cp = g_state.checkpoints.back();
            g_state.currentTick = cp.tick;
            if (g_state.mode == BotMode::Record) {
                if (g_state.replay.actions.size() > cp.actionCount) {
                    g_state.replay.actions.resize(cp.actionCount);
                }
            } else if (g_state.mode == BotMode::Playback) {
                g_state.playbackCursor = cp.actionCount;
            }
        } else {
            g_state.currentTick = 0;
            g_state.playbackCursor = 0;
            g_state.checkpoints.clear();
        }
    }

    void levelComplete() {
        using namespace minibot;
        if (g_state.autoSaveOnWin && !g_state.replay.actions.empty()) {
            (void)Gdr2Codec::saveToFile(getReplaysDirectory() / g_state.activeReplayFile, g_state.replay);
        }
        bool shouldProtect = g_state.safeMode || (g_state.autoSafeMode && (g_state.noclip || g_state.noSpikes || g_state.noSolids || g_state.jumpHack || g_state.mode == BotMode::Playback || g_state.speedhack != 1.0f));
        if (shouldProtect) {
            this->resetLevel();
            return;
        }
        PlayLayer::levelComplete();
    }
};

// GJBaseGameLayer hook for iPad Touch Recording, Freeze Player, Jump Hack & No Spikes/Solids
class $modify(MiniBotInputHook, GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        using namespace minibot;
        if (g_state.freezePlayer && m_player1) {
            return;
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (g_state.jumpHack && m_player1) {
            m_player1->m_isOnGround = true;
        }
    }
class $modify(MiniBotMenuHook, MenuLayer) {
    bool init() override {
        if (!MenuLayer::init()) return false;
        auto trigger = minibot::StudioTriggerOverlay::create();
        trigger->setZOrder(1050);
        this->addChild(trigger);
        return true;
    }
};

class $modify(MiniBotPauseHook, PauseLayer) {
    void customSetup() override {
        PauseLayer::customSetup();
        auto trigger = minibot::StudioTriggerOverlay::create();
        trigger->setZOrder(1050);
        this->addChild(trigger);
    }
};

class $modify(MiniBotKeyHook, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        if (down && !repeat && key == KEY_Tab) {
            if (auto scene = CCScene::get()) {
                if (auto existing = scene->getChildByID("minibot-studio-popup")) {
                    existing->removeFromParent();
                } else if (auto popup = minibot::MiniBotStudioPopup::create()) {
                    popup->setID("minibot-studio-popup");
                    popup->show();
                }
            }
            return true;
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);
    }
};


    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objs, int count, float dt) {
        using namespace minibot;
        if (objs) {
            for (int i = 0; i < count; ++i) {
                auto obj = (*objs)[i];
                if (!obj) continue;
                if (g_state.noSpikes && obj->m_objectType == GameObjectType::Hazard) return;
                if (g_state.noSolids && obj->m_objectType == GameObjectType::Solid) return;
            }
        }
        GJBaseGameLayer::collisionCheckObjects(player, objs, count, dt);
    }

    void queueButton(int button, bool push, bool isPlayer2, double timestamp) {
        using namespace minibot;
        if (g_state.mode == BotMode::Playback && g_state.ignoreInputOnPlayback) {
            return;
        }
        GJBaseGameLayer::queueButton(button, push, isPlayer2, timestamp);

        if (push) {
            using clock = std::chrono::steady_clock;
            double nowSec = std::chrono::duration<double>(clock::now().time_since_epoch()).count();
            g_state.clickTimestamps.push_back(nowSec);
        }

        if (g_state.mode == BotMode::Record) {
            PlayerObject* target = isPlayer2 ? m_player2 : m_player1;
            MacroAction act;
            act.tick = g_state.currentTick;
            act.button = static_cast<uint8_t>(button);
            act.down = push;
            act.player2 = isPlayer2;
            if (target) {
                act.x = target->getPositionX();
                act.y = target->getPositionY();
                act.yVel = target->m_yVelocity;
            }
            g_state.replay.actions.push_back(act);
            g_state.replay.totalTicks = g_state.currentTick;
        }
    }
};
