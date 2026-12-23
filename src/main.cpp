#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/loader/SettingV3.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace geode::prelude;

namespace minibot {

enum class BotMode : uint8_t {
    Disabled = 0,
    Record = 1,
    Playback = 2
};

enum class StudioCategory : uint8_t {
    General = 0,
    Macros = 1,
    Physics = 2,
    Assists = 3,
    Visuals = 4,
    Replays = 5
};

struct MacroAction {
    uint64_t tick = 0;
    int button = 1;
    bool push = true;
    bool player2 = false;
    float xPos = 0.0f;
    float yPos = 0.0f;
    double yVel = 0.0;
};

struct ReplayMetadata {
    std::string levelName = "Unknown Level";
    int levelID = 0;
    float tps = 240.0f;
    uint64_t totalTicks = 0;
    uint64_t createdEpoch = 0;
    std::string author = "MiniBot";
};

struct CheckpointSnapshot {
    uint64_t tick = 0;
    float xPos = 0.0f;
    float yPos = 0.0f;
    double yVel = 0.0;
    float rotation = 0.0f;
    bool isUpsideDown = false;
    size_t recordedActionCount = 0;
};

struct StudioState {
    BotMode mode = BotMode::Disabled;
    StudioCategory activeCategory = StudioCategory::General;

    // Physics & Timing
    float speedhack = 1.0f;
    bool frameStepperEnabled = false;
    bool stepPending = false;
    bool lock240Tps = true;
    bool isBotInjecting = false;
    bool physicsBypass = false;
    float physicsTps = 360.0f;
    bool freezePlayer = false;

    uint64_t currentTick = 0;
    size_t playbackCursor = 0;

    // Assists
    bool noclip = false;
    bool noSpikes = false;
    bool noSolids = false;
    bool jumpHack = false;
    bool safeMode = true;
    bool autoSafeMode = true;
    bool practiceFix = true;

    // Automation & QoL
    bool ignoreInputOnPlayback = true;
    bool autoSaveOnWin = true;
    bool stopOnDeath = false;
    bool instantRespawn = false;
    bool autoPractice = false;

    // Visuals & HUD
    bool hideTrail = false;
    bool hideAttempts = false;
    bool showHitboxes = false;
    bool trajectoryPreview = false;
    bool unlockAllIcons = false;

    bool showHud = true;
    bool hudShowCps = true;
    bool hudShowAcc = true;
    bool hudShowTick = true;
    bool hudShowSpeed = true;

    // Telemetry
    uint64_t totalClicks = 0;
    uint64_t accurateClicks = 0;
    std::deque<double> recentClickTimestamps;

    std::vector<CheckpointSnapshot> checkpoints;
    std::vector<MacroAction> replay;
    ReplayMetadata metadata;
    std::string activeReplayFile = "autosave.gdr2";
    std::string statusBanner = "Ready";

    float activeTps() const {
        if (physicsBypass) return std::clamp(physicsTps, 60.0f, 1440.0f);
        if (lock240Tps) return 240.0f;
        return 240.0f;
    }

    double currentSeconds() const {
        double now = std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count();
        return now;
    }

    void recordClickTelemetry(bool accurate = true) {
        double now = currentSeconds();
        recentClickTimestamps.push_back(now);
        while (!recentClickTimestamps.empty() && (now - recentClickTimestamps.front()) > 1.0) {
            recentClickTimestamps.pop_front();
        }
        totalClicks++;
        if (accurate) accurateClicks++;
    }

    float computeCps() {
        double now = currentSeconds();
        while (!recentClickTimestamps.empty() && (now - recentClickTimestamps.front()) > 1.0) {
            recentClickTimestamps.pop_front();
        }
        return static_cast<float>(recentClickTimestamps.size());
    }

    float computeAccuracy() const {
        if (totalClicks == 0) return 100.0f;
        return (static_cast<float>(accurateClicks) / static_cast<float>(totalClicks)) * 100.0f;
    }

    void resetSessionCounters() {
        currentTick = 0;
        playbackCursor = 0;
        totalClicks = 0;
        accurateClicks = 0;
        recentClickTimestamps.clear();
    }
};

static StudioState g_state;

inline std::string pathFilenameString(std::filesystem::path const& path) {
    std::optional<asp::fs::PathView> view = asp::fs::PathView(path.string()).filename();
    if (view.has_value()) {
        return std::string(view->native());
    }
    return path.filename().string();
}

inline std::filesystem::path getReplaysDirectory() {
    auto dir = Mod::get()->getSaveDir() / "replays";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    // Ensure at least one placeholder .gdr2 file exists so iOS UIDocumentPicker
    // opens directly into the replays folder rather than failing on an empty directory.
    auto placeholder = dir / "autosave.gdr2";
    if (!std::filesystem::exists(placeholder, ec)) {
        std::ofstream out(placeholder, std::ios::binary);
        if (out.is_open()) {
            const char magic[4] = { 'G', 'D', 'R', '2' };
            uint32_t version = 2;
            float tps = 240.0f;
            int32_t levelID = 0;
            uint64_t totalTicks = 0;
            uint64_t createdEpoch = static_cast<uint64_t>(std::time(nullptr));
            uint32_t nameLen = 9;
            const char* levelName = "Autosave ";
            uint32_t authorLen = 7;
            const char* author = "MiniBot";
            uint32_t actionCount = 0;

            out.write(magic, 4);
            out.write(reinterpret_cast<const char*>(&version), sizeof(version));
            out.write(reinterpret_cast<const char*>(&tps), sizeof(tps));
            out.write(reinterpret_cast<const char*>(&levelID), sizeof(levelID));
            out.write(reinterpret_cast<const char*>(&totalTicks), sizeof(totalTicks));
            out.write(reinterpret_cast<const char*>(&createdEpoch), sizeof(createdEpoch));
            out.write(reinterpret_cast<const char*>(&nameLen), sizeof(nameLen));
            out.write(levelName, nameLen);
            out.write(reinterpret_cast<const char*>(&authorLen), sizeof(authorLen));
            out.write(author, authorLen);
            out.write(reinterpret_cast<const char*>(&actionCount), sizeof(actionCount));
        }
    }

    return dir;
}

inline std::string makeLevelMacroFilename() {
    std::string raw = "macro";
    if (auto* pl = PlayLayer::get()) {
        if (pl->m_level) {
            std::string lvlName = pl->m_level->m_levelName;
            if (!lvlName.empty()) {
                raw = lvlName;
            }
        }
    }

    std::string sanitized;
    sanitized.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == ' ') {
            sanitized.push_back(static_cast<char>(ch));
        } else {
            sanitized.push_back('_');
        }
    }

    while (!sanitized.empty() && sanitized.front() == ' ') sanitized.erase(sanitized.begin());
    while (!sanitized.empty() && sanitized.back() == ' ') sanitized.pop_back();
    if (sanitized.empty()) sanitized = "macro";

    return sanitized + ".gdr2";
}

class Gdr2Codec {
public:
    static bool saveToFile(
        std::filesystem::path const& path,
        ReplayMetadata const& meta,
        std::vector<MacroAction> const& actions
    ) {
        std::error_code ec;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
        }

        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;

        const char magic[4] = { 'G', 'D', 'R', '2' };
        uint32_t version = 2;
        float tps = meta.tps;
        int32_t levelID = meta.levelID;
        uint64_t totalTicks = meta.totalTicks;
        uint64_t createdEpoch = meta.createdEpoch != 0
            ? meta.createdEpoch
            : static_cast<uint64_t>(std::time(nullptr));

        out.write(magic, 4);
        out.write(reinterpret_cast<const char*>(&version), sizeof(version));
        out.write(reinterpret_cast<const char*>(&tps), sizeof(tps));
        out.write(reinterpret_cast<const char*>(&levelID), sizeof(levelID));
        out.write(reinterpret_cast<const char*>(&totalTicks), sizeof(totalTicks));
        out.write(reinterpret_cast<const char*>(&createdEpoch), sizeof(createdEpoch));

        writeString(out, meta.levelName);
        writeString(out, meta.author);

        uint32_t count = static_cast<uint32_t>(actions.size());
        out.write(reinterpret_cast<const char*>(&count), sizeof(count));

        for (auto const& act : actions) {
            out.write(reinterpret_cast<const char*>(&act.tick), sizeof(act.tick));
            int32_t btn = static_cast<int32_t>(act.button);
            uint8_t flags = static_cast<uint8_t>((act.push ? 1 : 0) | (act.player2 ? 2 : 0));
            out.write(reinterpret_cast<const char*>(&btn), sizeof(btn));
            out.write(reinterpret_cast<const char*>(&flags), sizeof(flags));
            out.write(reinterpret_cast<const char*>(&act.xPos), sizeof(act.xPos));
            out.write(reinterpret_cast<const char*>(&act.yPos), sizeof(act.yPos));
            out.write(reinterpret_cast<const char*>(&act.yVel), sizeof(act.yVel));
        }

        out.flush();
        return out.good();
    }

    static bool loadFromFile(
        std::filesystem::path const& path,
        ReplayMetadata& outMeta,
        std::vector<MacroAction>& outActions
    ) {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) return false;

        char magic[4] = {};
        in.read(magic, 4);
        if (!in.good() || std::memcmp(magic, "GDR2", 4) != 0) return false;

        uint32_t version = 0;
        float tps = 240.0f;
        int32_t levelID = 0;
        uint64_t totalTicks = 0;
        uint64_t createdEpoch = 0;

        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&tps), sizeof(tps));
        in.read(reinterpret_cast<char*>(&levelID), sizeof(levelID));
        in.read(reinterpret_cast<char*>(&totalTicks), sizeof(totalTicks));
        in.read(reinterpret_cast<char*>(&createdEpoch), sizeof(createdEpoch));
        if (!in.good()) return false;

        std::string levelName;
        std::string author;
        if (!readString(in, levelName)) return false;
        if (!readString(in, author)) return false;

        uint32_t count = 0;
        in.read(reinterpret_cast<char*>(&count), sizeof(count));
        if (!in.good() || count > 5000000u) return false;

        std::vector<MacroAction> parsed;
        parsed.reserve(count);

        for (uint32_t i = 0; i < count; ++i) {
            MacroAction act{};
            int32_t btn = 1;
            uint8_t flags = 0;

            in.read(reinterpret_cast<char*>(&act.tick), sizeof(act.tick));
            in.read(reinterpret_cast<char*>(&btn), sizeof(btn));
            in.read(reinterpret_cast<char*>(&flags), sizeof(flags));
            in.read(reinterpret_cast<char*>(&act.xPos), sizeof(act.xPos));
            in.read(reinterpret_cast<char*>(&act.yPos), sizeof(act.yPos));
            in.read(reinterpret_cast<char*>(&act.yVel), sizeof(act.yVel));

            if (!in.good()) return false;

            act.button = static_cast<int>(btn);
            act.push = (flags & 1u) != 0;
            act.player2 = (flags & 2u) != 0;
            parsed.push_back(act);
        }

        std::sort(parsed.begin(), parsed.end(), [](MacroAction const& a, MacroAction const& b) {
            return a.tick < b.tick;
        });

        outMeta.levelName = levelName;
        outMeta.levelID = levelID;
        outMeta.tps = tps > 0.0f ? tps : 240.0f;
        outMeta.totalTicks = totalTicks;
        outMeta.createdEpoch = createdEpoch;
        outMeta.author = author;
        outActions = std::move(parsed);
        return true;
    }

private:
    static void writeString(std::ofstream& out, std::string const& s) {
        uint32_t len = static_cast<uint32_t>(s.size());
        out.write(reinterpret_cast<const char*>(&len), sizeof(len));
        if (len > 0) {
            out.write(s.data(), len);
        }
    }

    static bool readString(std::ifstream& in, std::string& out) {
        uint32_t len = 0;
        in.read(reinterpret_cast<char*>(&len), sizeof(len));
        if (!in.good() || len > 65536u) return false;
        out.resize(len);
        if (len > 0) {
            in.read(out.data(), len);
        }
        return in.good();
    }
};

class MiniBotStudioPopup : public geode::Popup<> {
protected:
    CCLayer* m_contentLayer = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    TextInput* m_macroNameInput = nullptr;
    TextInput* m_speedInput = nullptr;
    std::vector<CCMenuItemSpriteExtra*> m_tabButtons;

    bool setup() override {
        this->setTitle("MiniBot Studio");
        this->setID("minibot-studio-popup");

        auto winSize = m_mainLayer->getContentSize();

        m_contentLayer = CCLayer::create();
        m_contentLayer->setContentSize(winSize);
        m_mainLayer->addChild(m_contentLayer, 2);

        m_statusLabel = CCLabelBMFont::create(g_state.statusBanner.c_str(), "chatFont.fnt");
        m_statusLabel->setScale(0.55f);
        m_statusLabel->setColor({ 180, 230, 255 });
        m_statusLabel->setPosition({ winSize.width * 0.5f, 16.0f });
        m_mainLayer->addChild(m_statusLabel, 5);

        buildTabBar();
        rebuildCategoryContent();
        return true;
    }

    void refreshStatus(std::string const& msg) {
        g_state.statusBanner = msg;
        if (m_statusLabel) {
            m_statusLabel->setString(g_state.statusBanner.c_str());
        }
    }

    void buildTabBar() {
        auto winSize = m_mainLayer->getContentSize();
        auto tabMenu = CCMenu::create();
        tabMenu->setPosition({ 0.0f, 0.0f });
        m_mainLayer->addChild(tabMenu, 4);

        const char* names[6] = {
            "General", "Macros", "Physics", "Assists", "Visuals", "Replays"
        };

        float startX = 48.0f;
        float spacing = (winSize.width - 96.0f) / 5.0f;
        float y = winSize.height - 46.0f;

        m_tabButtons.clear();
        for (int i = 0; i < 6; ++i) {
            bool active = static_cast<int>(g_state.activeCategory) == i;
            auto spr = ButtonSprite::create(
                names[i],
                54,
                true,
                "goldFont.fnt",
                active ? "GJ_button_01.png" : "GJ_button_04.png",
                22.0f,
                0.42f
            );
            auto btn = CCMenuItemSpriteExtra::create(
                spr,
                this,
                menu_selector(MiniBotStudioPopup::onSelectTab)
            );
            btn->setTag(i);
            btn->setPosition({ startX + spacing * static_cast<float>(i), y });
            tabMenu->addChild(btn);
            m_tabButtons.push_back(btn);
        }
    }

    void onSelectTab(CCObject* sender) {
        int tag = sender->getTag();
        g_state.activeCategory = static_cast<StudioCategory>(tag);
        for (size_t i = 0; i < m_tabButtons.size(); ++i) {
            bool active = static_cast<int>(i) == tag;
            const char* names[6] = {
                "General", "Macros", "Physics", "Assists", "Visuals", "Replays"
            };
            auto spr = ButtonSprite::create(
                names[i],
                54,
                true,
                "goldFont.fnt",
                active ? "GJ_button_01.png" : "GJ_button_04.png",
                22.0f,
                0.42f
            );
            m_tabButtons[i]->setNormalImage(spr);
        }
        rebuildCategoryContent();
    }

    void addBindToggle(CCMenu* menu, const char* label, float x, float y, bool* target) {
        auto toggler = CCMenuItemToggler::createWithStandardSprites(
            this,
            menu_selector(MiniBotStudioPopup::onToggleBool),
            0.68f
        );
        toggler->toggle(*target);
        toggler->setUserData(target);
        toggler->setPosition({ x, y });
        menu->addChild(toggler);

        auto text = CCLabelBMFont::create(label, "bigFont.fnt");
        text->setScale(0.36f);
        text->setAnchorPoint({ 0.0f, 0.5f });
        text->setPosition({ x + 16.0f, y });
        m_contentLayer->addChild(text);
    }

    void onToggleBool(CCObject* sender) {
        auto* toggler = static_cast<CCMenuItemToggler*>(sender);
        auto* ptr = static_cast<bool*>(toggler->getUserData());
        if (ptr) {
            *ptr = !toggler->isToggled();
            refreshStatus("Updated setting");
        }
    }

    void addActionButton(CCMenu* menu, const char* title, float x, float y, SEL_MenuHandler selector, const char* bg = "GJ_button_01.png") {
        auto spr = ButtonSprite::create(title, 86, true, "goldFont.fnt", bg, 24.0f, 0.45f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, selector);
        btn->setPosition({ x, y });
        menu->addChild(btn);
    }

    const char* modeLabelText() const {
        switch (g_state.mode) {
            case BotMode::Disabled: return "Mode: Disabled";
            case BotMode::Record:   return "Mode: Record";
            case BotMode::Playback: return "Mode: Playback";
        }
        return "Mode: Disabled";
    }

    void rebuildCategoryContent() {
        if (!m_contentLayer) return;
        m_contentLayer->removeAllChildrenWithCleanup(true);
        m_macroNameInput = nullptr;
        m_speedInput = nullptr;

        auto winSize = m_mainLayer->getContentSize();
        auto menu = CCMenu::create();
        menu->setPosition({ 0.0f, 0.0f });
        m_contentLayer->addChild(menu);

        switch (g_state.activeCategory) {
            case StudioCategory::General: {
                const char* modeBg = "GJ_button_04.png";
                if (g_state.mode == BotMode::Record) modeBg = "GJ_button_06.png";
                else if (g_state.mode == BotMode::Playback) modeBg = "GJ_button_01.png";

                auto modeSpr = ButtonSprite::create(modeLabelText(), 138, true, "goldFont.fnt", modeBg, 26.0f, 0.50f);
                auto modeBtn = CCMenuItemSpriteExtra::create(modeSpr, this, menu_selector(MiniBotStudioPopup::onCycleMode));
                modeBtn->setPosition({ 112.0f, 202.0f });
                menu->addChild(modeBtn);

                if (g_state.activeReplayFile.empty()) {
                    g_state.activeReplayFile = makeLevelMacroFilename();
                }

                m_macroNameInput = TextInput::create(168.0f, "Macro filename (.gdr2)");
                m_macroNameInput->setString(g_state.activeReplayFile);
                m_macroNameInput->setPosition({ 296.0f, 202.0f });
                m_macroNameInput->setCallback([this](std::string const& text) {
                    g_state.activeReplayFile = text.empty() ? makeLevelMacroFilename() : text;
                });
                m_contentLayer->addChild(m_macroNameInput);

                addActionButton(menu, "New", 92.0f, 166.0f, menu_selector(MiniBotStudioPopup::onNewMacro), "GJ_button_05.png");
                addActionButton(menu, "Save .gdr2", 220.0f, 166.0f, menu_selector(MiniBotStudioPopup::onSaveMacro), "GJ_button_01.png");
                addActionButton(menu, "Load .gdr2", 348.0f, 166.0f, menu_selector(MiniBotStudioPopup::onLoadMacro), "GJ_button_02.png");

                addBindToggle(menu, "Ignore Input on Playback", 52.0f, 126.0f, &g_state.ignoreInputOnPlayback);
                addBindToggle(menu, "Auto-Save on Level Win",   52.0f, 98.0f,  &g_state.autoSaveOnWin);
                addBindToggle(menu, "Stop Recording on Death",  52.0f, 70.0f,  &g_state.stopOnDeath);
                addBindToggle(menu, "Auto Safe Mode on Bot",    52.0f, 42.0f,  &g_state.autoSafeMode);
                break;
            }

            case StudioCategory::Macros: {
                std::string info = fmt::format(
                    "File: {} | Actions: {} | TPS: {:.0f}",
                    g_state.activeReplayFile,
                    g_state.replay.size(),
                    g_state.metadata.tps
                );
                auto infoLabel = CCLabelBMFont::create(info.c_str(), "chatFont.fnt");
                infoLabel->setScale(0.62f);
                infoLabel->setPosition({ winSize.width * 0.5f, 202.0f });
                m_contentLayer->addChild(infoLabel);

                addActionButton(menu, "New Macro",    118.0f, 158.0f, menu_selector(MiniBotStudioPopup::onNewMacro), "GJ_button_05.png");
                addActionButton(menu, "Save Macro",   322.0f, 158.0f, menu_selector(MiniBotStudioPopup::onSaveMacro), "GJ_button_01.png");
                addActionButton(menu, "Load Macro",   118.0f, 114.0f, menu_selector(MiniBotStudioPopup::onLoadMacro), "GJ_button_02.png");
                addActionButton(menu, "Trim Last 10", 322.0f, 114.0f, menu_selector(MiniBotStudioPopup::onTrimMacro), "GJ_button_06.png");
                break;
            }

            case StudioCategory::Physics: {
                auto speedLbl = CCLabelBMFont::create("Speedhack:", "bigFont.fnt");
                speedLbl->setScale(0.40f);
                speedLbl->setAnchorPoint({ 0.0f, 0.5f });
                speedLbl->setPosition({ 52.0f, 202.0f });
                m_contentLayer->addChild(speedLbl);

                m_speedInput = TextInput::create(92.0f, "1.00");
                m_speedInput->setCommonFilter(CommonFilter::Float);
                m_speedInput->setString(fmt::format("{:.2f}", g_state.speedhack));
                m_speedInput->setPosition({ 210.0f, 202.0f });
                m_speedInput->setCallback([this](std::string const& text) {
                    if (auto parsed = geode::utils::numFromString<float>(text)) {
                        g_state.speedhack = std::clamp(*parsed, 0.01f, 50.0f);
                        refreshStatus(fmt::format("Speedhack: {:.2f}x", g_state.speedhack));
                    }
                });
                m_contentLayer->addChild(m_speedInput);

                addBindToggle(menu, "Physics Bypass (360 TPS)", 52.0f, 166.0f, &g_state.physicsBypass);
                addBindToggle(menu, "1-Tick Frame Stepper",     52.0f, 136.0f, &g_state.frameStepperEnabled);
                addBindToggle(menu, "Lock 240Hz Physics Step",  52.0f, 106.0f, &g_state.lock240Tps);
                addBindToggle(menu, "Freeze Player",            52.0f, 76.0f,  &g_state.freezePlayer);

                addActionButton(menu, "Advance +1 Tick", 146.0f, 44.0f, menu_selector(MiniBotStudioPopup::onStepTick), "GJ_button_01.png");
                break;
            }

            case StudioCategory::Assists: {
                addBindToggle(menu, "Noclip",                    52.0f, 202.0f, &g_state.noclip);
                addBindToggle(menu, "No Spikes",                 52.0f, 174.0f, &g_state.noSpikes);
                addBindToggle(menu, "No Solids",                 52.0f, 146.0f, &g_state.noSolids);
                addBindToggle(menu, "Jump Hack",                 52.0f, 118.0f, &g_state.jumpHack);
                addBindToggle(menu, "Safe Mode",                 52.0f, 90.0f,  &g_state.safeMode);
                addBindToggle(menu, "Practice Checkpoint Fix",   52.0f, 62.0f,  &g_state.practiceFix);
                addBindToggle(menu, "Instant Respawn",          264.0f, 202.0f, &g_state.instantRespawn);
                break;
            }

            case StudioCategory::Visuals: {
                addBindToggle(menu, "Hide Attempts",        52.0f, 202.0f, &g_state.hideAttempts);
                addBindToggle(menu, "Hide Trail",           52.0f, 172.0f, &g_state.hideTrail);
                addBindToggle(menu, "Unlock All Icons",     52.0f, 142.0f, &g_state.unlockAllIcons);
                addBindToggle(menu, "Auto Practice Mode",   52.0f, 112.0f, &g_state.autoPractice);
                addBindToggle(menu, "Show Hitboxes",        52.0f, 82.0f,  &g_state.showHitboxes);
                addBindToggle(menu, "Trajectory Preview",   52.0f, 52.0f,  &g_state.trajectoryPreview);
                break;
            }

            case StudioCategory::Replays: {
                addBindToggle(menu, "Show HUD Overlay",     52.0f, 202.0f, &g_state.showHud);
                addBindToggle(menu, "HUD: CPS Counter",     52.0f, 172.0f, &g_state.hudShowCps);
                addBindToggle(menu, "HUD: Accuracy %",      52.0f, 142.0f, &g_state.hudShowAcc);
                addBindToggle(menu, "HUD: Current Tick",    52.0f, 112.0f, &g_state.hudShowTick);
                addBindToggle(menu, "HUD: Speed Multiplier",52.0f, 82.0f,  &g_state.hudShowSpeed);

                addActionButton(menu, "Instant Complete", 150.0f, 46.0f, menu_selector(MiniBotStudioPopup::onInstantComplete), "GJ_button_06.png");
                break;
            }
        }
    }

    void onCycleMode(CCObject*) {
        uint8_t next = (static_cast<uint8_t>(g_state.mode) + 1u) % 3u;
        g_state.mode = static_cast<BotMode>(next);
        if (g_state.mode == BotMode::Record) {
            g_state.replay.clear();
            g_state.checkpoints.clear();
            g_state.resetSessionCounters();
            g_state.metadata.tps = g_state.activeTps();
            if (auto* pl = PlayLayer::get(); pl && pl->m_level) {
                g_state.metadata.levelName = pl->m_level->m_levelName;
                g_state.metadata.levelID = pl->m_level->m_levelID;
            }
            if (g_state.autoSafeMode) g_state.safeMode = true;
            refreshStatus("Recording armed");
        } else if (g_state.mode == BotMode::Playback) {
            g_state.playbackCursor = 0;
            if (g_state.autoSafeMode) g_state.safeMode = true;
            refreshStatus(fmt::format("Playback armed ({} actions)", g_state.replay.size()));
        } else {
            refreshStatus("Bot disabled");
        }
        rebuildCategoryContent();
    }

    void onNewMacro(CCObject*) {
        g_state.replay.clear();
        g_state.checkpoints.clear();
        g_state.resetSessionCounters();
        g_state.activeReplayFile = makeLevelMacroFilename();
        g_state.metadata = ReplayMetadata{};
        g_state.metadata.tps = g_state.activeTps();
        if (auto* pl = PlayLayer::get(); pl && pl->m_level) {
            g_state.metadata.levelName = pl->m_level->m_levelName;
            g_state.metadata.levelID = pl->m_level->m_levelID;
        }
        refreshStatus("Created blank macro");
        rebuildCategoryContent();
    }

    void onSaveMacro(CCObject*) {
        std::string fileName = g_state.activeReplayFile;
        if (m_macroNameInput) {
            std::string typed = m_macroNameInput->getString();
            if (!typed.empty()) fileName = typed;
        }
        if (fileName.empty()) fileName = makeLevelMacroFilename();
        if (fileName.size() < 5 || fileName.substr(fileName.size() - 5) != ".gdr2") {
            fileName += ".gdr2";
        }
        g_state.activeReplayFile = fileName;
        g_state.metadata.tps = g_state.activeTps();
        g_state.metadata.totalTicks = g_state.currentTick;
        g_state.metadata.createdEpoch = static_cast<uint64_t>(std::time(nullptr));

        auto targetPath = getReplaysDirectory() / fileName;
        if (Gdr2Codec::saveToFile(targetPath, g_state.metadata, g_state.replay)) {
            refreshStatus(fmt::format("Saved {} ({} acts)", fileName, g_state.replay.size()));
        } else {
            refreshStatus("Failed to save .gdr2");
        }
    }

    void onLoadMacro(CCObject*) {
        auto replaysDir = getReplaysDirectory();
        geode::utils::file::FilePickOptions options;
        options.defaultPath = replaysDir;
        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "GDR2 Macro Replays";
        filter.files = { "*.gdr2" };
        options.filters.push_back(filter);

        geode::async::spawn(
            geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, options),
            [this](geode::Result<std::optional<std::filesystem::path>> res) {
                if (!res.isOk()) {
                    refreshStatus("File picker error");
                    return;
                }
                auto optPath = res.unwrap();
                if (!optPath.has_value()) {
                    refreshStatus("Load cancelled");
                    return;
                }
                auto chosen = optPath.value();
                ReplayMetadata loadedMeta;
                std::vector<MacroAction> loadedActions;
                if (Gdr2Codec::loadFromFile(chosen, loadedMeta, loadedActions)) {
                    g_state.metadata = std::move(loadedMeta);
                    g_state.replay = std::move(loadedActions);
                    g_state.playbackCursor = 0;
                    g_state.activeReplayFile = pathFilenameString(chosen);
                    g_state.mode = BotMode::Playback;
                    refreshStatus(fmt::format("Loaded {} ({} acts)", g_state.activeReplayFile, g_state.replay.size()));
                    rebuildCategoryContent();
                } else {
                    refreshStatus("Invalid .gdr2 file");
                }
            }
        );
    }

    void onTrimMacro(CCObject*) {
        size_t n = std::min<size_t>(10, g_state.replay.size());
        g_state.replay.resize(g_state.replay.size() - n);
        refreshStatus(fmt::format("Trimmed {} actions", n));
        rebuildCategoryContent();
    }

    void onStepTick(CCObject*) {
        g_state.frameStepperEnabled = true;
        g_state.stepPending = true;
        refreshStatus("Stepped +1 tick");
    }

    void onInstantComplete(CCObject*) {
        if (auto* pl = PlayLayer::get()) {
            if (g_state.autoSafeMode) g_state.safeMode = true;
            pl->levelComplete();
            refreshStatus("Triggered level complete");
        } else {
            refreshStatus("Enter a level first");
        }
    }

public:
    static MiniBotStudioPopup* create() {
        auto ret = new MiniBotStudioPopup();
        if (ret && ret->initAnchored(440.0f, 286.0f)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class StudioTriggerOverlay : public CCLayer {
protected:
    bool init() override {
        if (!CCLayer::init()) return false;
        this->setID("minibot-trigger-overlay");
        this->setTouchEnabled(true);

        auto menu = CCMenu::create();
        menu->setPosition({ 0.0f, 0.0f });
        this->addChild(menu);

        // 48-segment solid white circle with a thin 0.75f centered black square outline
        auto iconNode = CCDrawNode::create();
        iconNode->setContentSize({ 28.0f, 28.0f });
        CCPoint center = { 14.0f, 14.0f };

        constexpr int kSegments = 48;
        constexpr float kRadius = 11.5f;
        CCPoint circleVerts[kSegments];
        for (int i = 0; i < kSegments; ++i) {
            float theta = (2.0f * 3.14159265358979323846f * static_cast<float>(i)) / static_cast<float>(kSegments);
            circleVerts[i] = CCPoint{
                center.x + kRadius * std::cos(theta),
                center.y + kRadius * std::sin(theta)
            };
        }
        iconNode->drawPolygon(
            circleVerts,
            kSegments,
            ccc4f(1.0f, 1.0f, 1.0f, 0.94f),
            0.0f,
            ccc4f(0.0f, 0.0f, 0.0f, 0.0f)
        );

        constexpr float kHalfBox = 4.5f;
        CCPoint squareVerts[4] = {
            { center.x - kHalfBox, center.y - kHalfBox },
            { center.x + kHalfBox, center.y - kHalfBox },
            { center.x + kHalfBox, center.y + kHalfBox },
            { center.x - kHalfBox, center.y + kHalfBox }
        };
        iconNode->drawPolygon(
            squareVerts,
            4,
            ccc4f(0.0f, 0.0f, 0.0f, 0.0f),
            0.75f,
            ccc4f(0.05f, 0.05f, 0.07f, 1.0f)
        );

        auto btn = CCMenuItemSpriteExtra::create(
            iconNode,
            this,
            menu_selector(StudioTriggerOverlay::onOpenStudio)
        );
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        btn->setPosition({ 24.0f, winSize.height - 24.0f });
        menu->addChild(btn);

        return true;
    }

    void onOpenStudio(CCObject*) {
        if (auto* scene = CCScene::get()) {
            if (auto* existing = scene->getChildByID("minibot-studio-popup")) {
                existing->removeFromParent();
                return;
            }
        }
        if (auto* pl = PlayLayer::get()) {
            pl->pauseGame(false);
        }
        if (auto* popup = MiniBotStudioPopup::create()) {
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

class $modify(MiniBotSchedulerHook, CCScheduler) {
    void update(float dt) {
        using namespace minibot;

        if (PlayLayer::get() && g_state.frameStepperEnabled) {
            if (!g_state.stepPending) {
                return;
            }
            g_state.stepPending = false;
            float fixedStep = g_state.physicsBypass
                ? (1.0f / std::clamp(g_state.physicsTps, 60.0f, 1440.0f))
                : (1.0f / 240.0f);
            CCScheduler::update(fixedStep);
            return;
        }

        float effectiveDt = dt;
        if (g_state.physicsBypass) {
            effectiveDt = 1.0f / std::clamp(g_state.physicsTps, 60.0f, 1440.0f);
        } else if (g_state.lock240Tps && PlayLayer::get()) {
            effectiveDt = std::min(dt, 1.0f / 240.0f);
        }

        if (g_state.speedhack != 1.0f && g_state.speedhack > 0.001f) {
            effectiveDt *= g_state.speedhack;
        }

        CCScheduler::update(effectiveDt);
    }
};

class $modify(MiniBotStatsHook, GameStatsManager) {
    bool isItemUnlocked(UnlockType type, int key) {
        if (minibot::g_state.unlockAllIcons) {
            return true;
        }
        return GameStatsManager::isItemUnlocked(type, key);
    }
};

class $modify(MiniBotMenuLayerHook, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        if (!this->getChildByID("minibot-trigger-overlay")) {
            if (auto* overlay = minibot::StudioTriggerOverlay::create()) {
                this->addChild(overlay, 100);
            }
        }
        return true;
    }
};

class $modify(MiniBotPauseLayerHook, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        if (!this->getChildByID("minibot-trigger-overlay")) {
            if (auto* overlay = minibot::StudioTriggerOverlay::create()) {
                this->addChild(overlay, 100);
            }
        }
    }
};

class $modify(MiniBotKeyboardHook, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool isKeyDown, bool isKeyRepeat) {
        if (key == enumKeyCodes::KEY_Tab && isKeyDown && !isKeyRepeat) {
            if (auto* scene = CCScene::get()) {
                if (auto* existing = scene->getChildByID("minibot-studio-popup")) {
                    existing->removeFromParent();
                    return true;
                }
            }
            if (auto* pl = PlayLayer::get()) {
                pl->pauseGame(false);
            }
            if (auto* popup = minibot::MiniBotStudioPopup::create()) {
                popup->show();
                return true;
            }
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, isKeyDown, isKeyRepeat);
    }
};

class $modify(MiniBotPlayLayerHook, PlayLayer) {
    struct Fields {
        CCLabelBMFont* hudLabel = nullptr;
    };

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        using namespace minibot;
        g_state.resetSessionCounters();
        g_state.checkpoints.clear();

        if (level) {
            g_state.metadata.levelName = level->m_levelName;
            g_state.metadata.levelID = level->m_levelID;
            if (g_state.activeReplayFile.empty()) {
                g_state.activeReplayFile = makeLevelMacroFilename();
            }
        }

        if (g_state.autoPractice && !this->m_isPracticeMode) {
            this->togglePracticeMode(true);
        }

        if (!this->getChildByID("minibot-trigger-overlay")) {
            if (auto* overlay = StudioTriggerOverlay::create()) {
                this->addChild(overlay, 120);
            }
        }

        auto hud = CCLabelBMFont::create("", "chatFont.fnt");
        hud->setID("minibot-hud-label");
        hud->setScale(0.56f);
        hud->setAnchorPoint({ 1.0f, 1.0f });
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        hud->setPosition({ winSize.width - 10.0f, winSize.height - 8.0f });
        hud->setVisible(g_state.showHud);
        this->addChild(hud, 115);
        m_fields->hudLabel = hud;

        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        using namespace minibot;

        g_state.currentTick++;

        if (g_state.mode == BotMode::Playback) {
            while (g_state.playbackCursor < g_state.replay.size() &&
                   g_state.replay[g_state.playbackCursor].tick <= g_state.currentTick) {
                auto const& act = g_state.replay[g_state.playbackCursor];
                g_state.isBotInjecting = true;
                this->queueButton(act.button, act.push, act.player2, 0.0);
                g_state.isBotInjecting = false;
                if (act.push) {
                    g_state.recordClickTelemetry(true);
                }
                g_state.playbackCursor++;
            }
        }

        if (this->m_attemptLabel) {
            this->m_attemptLabel->setVisible(!g_state.hideAttempts);
        }

        if (this->m_player1 && this->m_player1->m_regularTrail) {
            this->m_player1->m_regularTrail->setVisible(!g_state.hideTrail);
        }

        if (m_fields->hudLabel) {
            m_fields->hudLabel->setVisible(g_state.showHud);
            if (g_state.showHud) {
                std::string hudText;
                if (g_state.hudShowTick) {
                    hudText += fmt::format("Tick: {}  ", g_state.currentTick);
                }
                if (g_state.hudShowCps) {
                    hudText += fmt::format("CPS: {:.1f}  ", g_state.computeCps());
                }
                if (g_state.hudShowAcc) {
                    hudText += fmt::format("Acc: {:.1f}%  ", g_state.computeAccuracy());
                }
                if (g_state.hudShowSpeed) {
                    hudText += fmt::format("Spd: {:.2f}x", g_state.speedhack);
                }
                m_fields->hudLabel->setString(hudText.c_str());
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        using namespace minibot;
        if (g_state.noclip) {
            return;
        }
        if (g_state.mode == BotMode::Record && g_state.stopOnDeath) {
            g_state.mode = BotMode::Disabled;
            g_state.statusBanner = "Recording stopped on death";
        }
        PlayLayer::destroyPlayer(player, object);
        if (g_state.instantRespawn) {
            this->resetLevel();
        }
    }

    void storeCheckpoint(CheckpointObject* checkpoint) {
        PlayLayer::storeCheckpoint(checkpoint);
        using namespace minibot;
        if (!g_state.practiceFix || !this->m_player1) return;

        CheckpointSnapshot snap{};
        snap.tick = g_state.currentTick;
        snap.xPos = this->m_player1->getPositionX();
        snap.yPos = this->m_player1->getPositionY();
        snap.yVel = this->m_player1->m_yVelocity;
        snap.rotation = this->m_player1->getRotation();
        snap.isUpsideDown = this->m_player1->m_isUpsideDown;
        snap.recordedActionCount = g_state.replay.size();
        g_state.checkpoints.push_back(snap);
    }

    void removeLastCheckpoint() {
        PlayLayer::removeLastCheckpoint();
        using namespace minibot;
        if (!g_state.checkpoints.empty()) {
            g_state.checkpoints.pop_back();
        }
    }

    void resetLevel() {
        using namespace minibot;
        bool hadPracticeCheckpoint = this->m_isPracticeMode && g_state.practiceFix && !g_state.checkpoints.empty();
        CheckpointSnapshot lastSnap{};
        if (hadPracticeCheckpoint) {
            lastSnap = g_state.checkpoints.back();
        }

        PlayLayer::resetLevel();

        if (hadPracticeCheckpoint) {
            g_state.currentTick = lastSnap.tick;
            if (this->m_player1) {
                this->m_player1->setPosition({ lastSnap.xPos, lastSnap.yPos });
                this->m_player1->m_yVelocity = lastSnap.yVel;
                this->m_player1->setRotation(lastSnap.rotation);
            }
            if (g_state.mode == BotMode::Record && lastSnap.recordedActionCount <= g_state.replay.size()) {
                g_state.replay.resize(lastSnap.recordedActionCount);
            } else if (g_state.mode == BotMode::Playback) {
                g_state.playbackCursor = 0;
                while (g_state.playbackCursor < g_state.replay.size() &&
                       g_state.replay[g_state.playbackCursor].tick < g_state.currentTick) {
                    g_state.playbackCursor++;
                }
            }
        } else {
            g_state.checkpoints.clear();
            g_state.resetSessionCounters();
        }
    }

    void levelComplete() {
        using namespace minibot;
        if (g_state.safeMode || (g_state.autoSafeMode && g_state.mode != BotMode::Disabled)) {
            this->m_isTestMode = true;
        }
        if (g_state.mode == BotMode::Record && g_state.autoSaveOnWin) {
            std::string fileName = g_state.activeReplayFile.empty()
                ? makeLevelMacroFilename()
                : g_state.activeReplayFile;
            g_state.metadata.tps = g_state.activeTps();
            g_state.metadata.totalTicks = g_state.currentTick;
            g_state.metadata.createdEpoch = static_cast<uint64_t>(std::time(nullptr));
            Gdr2Codec::saveToFile(getReplaysDirectory() / fileName, g_state.metadata, g_state.replay);
            g_state.statusBanner = fmt::format("Auto-saved {}", fileName);
        }
        PlayLayer::levelComplete();
    }
};

class $modify(MiniBotInputHook, GJBaseGameLayer) {
    void processCommands(float dt) {
        using namespace minibot;
        if (g_state.freezePlayer && this->m_player1) {
            this->m_player1->m_yVelocity = 0.0;
            return;
        }
        if (g_state.jumpHack && this->m_player1) {
            this->m_player1->m_isOnGround = true;
        }
        GJBaseGameLayer::processCommands(dt);
    }

    void collisionCheckObjects(PlayerObject* player, gd::vector<GameObject*>* objs, int count, float dt) {
        using namespace minibot;
        if (g_state.noSpikes && objs) {
            for (int i = 0; i < count; ++i) {
                auto* obj = (*objs)[i];
                if (obj && obj->m_objectType == GameObjectType::Hazard) {
                    (*objs)[i] = nullptr;
                }
            }
        }
        if (g_state.noSolids && objs) {
            for (int i = 0; i < count; ++i) {
                auto* obj = (*objs)[i];
                if (obj && obj->m_objectType == GameObjectType::Solid) {
                    (*objs)[i] = nullptr;
                }
            }
        }
        GJBaseGameLayer::collisionCheckObjects(player, objs, count, dt);
    }

    void queueButton(int button, bool push, bool isPlayer2, double timestamp) {
        using namespace minibot;

        if (g_state.isBotInjecting) {
            GJBaseGameLayer::queueButton(button, push, isPlayer2, timestamp);
            return;
        }

        if (g_state.mode == BotMode::Playback && g_state.ignoreInputOnPlayback) {
            return;
        }

        if (push) {
            g_state.recordClickTelemetry(true);
        }

        if (g_state.mode == BotMode::Record) {
            MacroAction act{};
            act.tick = g_state.currentTick;
            act.button = button;
            act.push = push;
            act.player2 = isPlayer2;
            if (auto* pl = PlayLayer::get(); pl && pl->m_player1) {
                act.xPos = pl->m_player1->getPositionX();
                act.yPos = pl->m_player1->getPositionY();
                act.yVel = pl->m_player1->m_yVelocity;
            }
            g_state.replay.push_back(act);
        }

        GJBaseGameLayer::queueButton(button, push, isPlayer2, timestamp);
    }
};
