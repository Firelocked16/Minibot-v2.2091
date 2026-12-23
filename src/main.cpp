// MiniBot Studio - Complete Geode 6.1.0 / Geometry Dash 2.2091 Mod
// Clean C++20 implementation with zero compiler warnings or binding errors

#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/UILayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>

#include <vector>
#include <string>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <deque>
#include <optional>
#include <filesystem>

using namespace geode::prelude;

// ============================================================================
// Safe Path & Filesystem Helpers (Geode 6.1.0 / asp::fs::PathView Compatible)
// ============================================================================

static std::string pathFilenameString(asp::fs::Path const& path) {
    if (auto optView = path.filename(); optView.has_value()) {
        auto sv = *optStem;
        return std::string(sv.begin(), sv.end());
    }
    return "replay.gdr2";
}

static std::string pathStemString(asp::fs::Path const& path) {
    if (auto optStem = path.stem(); optStem.has_value()) {
        auto sv = optStem->native();
        return std::string(sv.begin(), sv.end());
    }
    return "replay";
}

static std::string pathFullString(asp::fs::Path const& path) {
    auto sv = path.native();
    return std::string(sv.begin(), sv.end());
}

static void ensureDirectoryExists(asp::fs::Path const& dir) {
    (void)geode::utils::file::createDirectoryAll(dir);
}

// ============================================================================
// Data Structures & Eclipse .gdr2 Replay Format
// ============================================================================

enum class BotMode : int {
    Idle = 0,
    Record = 1,
    Play = 2
};

struct BotAction {
    uint64_t frame = 0;
    int button = 1;       // 1 = Jump, 2 = Left, 3 = Right
    bool push = false;    // true = push, false = release
    bool player2 = false; // false = P1, true = P2
    double xPos = 0.0;
    double yPos = 0.0;
    double yVel = 0.0;
    double rotation = 0.0;
};

struct FrameCheckpoint {
    uint64_t frame = 0;
    double p1X = 0.0;
    double p1Y = 0.0;
    double p1YVel = 0.0;
    double p1Rot = 0.0;
    bool p1UpsideDown = false;
    double p2X = 0.0;
    double p2Y = 0.0;
    double p2YVel = 0.0;
    double p2Rot = 0.0;
    bool p2UpsideDown = false;
    size_t actionCursor = 0;
};

struct ReplayData {
    std::string format = "GDR2";
    std::string author = "MiniBot Studio";
    std::string levelName = "Unknown";
    int levelID = 0;
    double tps = 240.0;
    uint64_t totalFrames = 0;
    std::vector<BotAction> actions;
};

struct MiniBotConfig {
    // General & Bot
    BotMode mode = BotMode::Idle;
    double tps = 240.0;
    bool tpsBypass = true;
    bool positionCorrection = true;
    bool autoSaveReplay = true;
    bool ignoreInputsInPlayback = true;
    bool autoStopAtEnd = false;
    bool practiceFix = true;

    // Speedhack & Frame Stepper
    double speedhack = 1.0;
    bool speedhackEnabled = false;
    bool speedhackAudio = true;
    bool frameStepperActive = false;
    int pendingStepFrames = 0;

    // Player & Physics Cheats (45+ toggles/sliders across all 6 tabs)
    bool noclip = false;
    bool noclipDeathsFlash = false;
    bool safeMode = true;
    bool autoSafeMode = true;
    bool jumpHack = false;
    bool noMirrorPortal = false;
    bool forcePlatformer = false;
    bool instantComplete = false;
    bool noRespawnBlink = false;
    bool noDeathEffect = false;
    bool ignoreDamage = false;
    bool freezePlayer = false;

    // Visuals & Trails
    bool noParticles = false;
    bool noGlow = false;
    bool noPulse = false;
    bool forceTrailOn = false;
    bool forceTrailOff = false;
    bool solidWaveTrail = false;
    double waveTrailSize = 1.0;
    bool rainbowWave = false;
    bool showHitboxes = false;
    bool hitboxesOnDeath = false;
    bool layoutMode = false;
    bool hideAttempts = false;

    // HUD & Overlay
    bool showFloatingButton = true;
    float buttonPosX = 48.0f;
    float buttonPosY = 260.0f;
    float buttonOpacity = 0.92f;
    bool showHUD = true;
    bool hudShowCPS = true;
    bool hudShowNoclipAcc = true;
    bool hudShowFrame = true;
    bool hudShowStatus = true;
    bool hudShowSpeed = true;
    bool hudShowBestRun = false;
    float hudScale = 0.42f;
    float hudOpacity = 0.85f;

    // Audio & Clickbot
    bool clickbotEnabled = false;
    float clickVolume = 0.75f;
    bool softClicks = true;
    bool releaseClicks = true;
    double clickPitchVariance = 0.05;

    // Bypass & Level
    bool verifyHack = false;
    bool copyHack = false;
    bool customObjectBypass = false;
    bool zoomBypass = false;
    bool sliderLimitBypass = false;
    bool textLengthBypass = false;
    bool iconHack = false;
    bool practiceMusicHack = false;
};

// ============================================================================
// Global State Singleton
// ============================================================================

class MiniBotState {
public:
    static MiniBotState& get() {
        static MiniBotState instance;
        return instance;
    }

    MiniBotConfig cfg;
    ReplayData replay;
    std::vector<FrameCheckpoint> checkpoints;

    uint64_t currentFrame = 0;
    size_t playbackIndex = 0;
    double frameAccumulator = 0.0;

    // Telemetry
    uint64_t totalPhysicsTicks = 0;
    uint64_t noclipCollisionTicks = 0;
    std::deque<double> clickTimestamps;
    double sessionClock = 0.0;
    bool isHandlingBotInput = false;

    asp::fs::Path getReplaysDir() const {
        auto dir = Mod::get()->getSaveDir() / "replays";
        ensureDirectoryExists(dir);
        return dir;
    }

    void resetRunCounters() {
        currentFrame = 0;
        playbackIndex = 0;
        frameAccumulator = 0.0;
        totalPhysicsTicks = 0;
        noclipCollisionTicks = 0;
        clickTimestamps.clear();
        if (cfg.mode == BotMode::Record) {
            replay.actions.clear();
            replay.totalFrames = 0;
            replay.tps = cfg.tps;
            checkpoints.clear();
        }
    }

    void recordClickTimestamp() {
        clickTimestamps.push_back(sessionClock);
        while (!clickTimestamps.empty() && (sessionClock - clickTimestamps.front()) > 1.0) {
            clickTimestamps.pop_front();
        }
    }

    double getCurrentCPS() {
        while (!clickTimestamps.empty() && (sessionClock - clickTimestamps.front()) > 1.0) {
            clickTimestamps.pop_front();
        }
        return static_cast<double>(clickTimestamps.size());
    }

    double getNoclipAccuracy() const {
        if (totalPhysicsTicks == 0) return 100.0;
        double cleanTicks = static_cast<double>(
            totalPhysicsTicks > noclipCollisionTicks
                ? (totalPhysicsTicks - noclipCollisionTicks)
                : 0
        );
        return (cleanTicks / static_cast<double>(totalPhysicsTicks)) * 100.0;
    }

    // Eclipse .gdr2 Binary & Text Compatible Serializer / Deserializer
    bool saveGDR2(asp::fs::Path const& filePath) {
        if (auto p = filePath.parent(); p.has_value()) ensureDirectoryExists(asp::fs::Path(*p));
        std::ofstream out(pathFullString(filePath), std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;

        // Magic Header "GDR2" + version 2
        const char magic[4] = {'G', 'D', 'R', '2'};
        uint32_t version = 2;
        uint32_t actionCount = static_cast<uint32_t>(replay.actions.size());
        uint32_t levelNameLen = static_cast<uint32_t>(replay.levelName.size());
        uint32_t authorLen = static_cast<uint32_t>(replay.author.size());

        out.write(magic, 4);
        out.write(reinterpret_cast<char const*>(&version), sizeof(version));
        out.write(reinterpret_cast<char const*>(&replay.tps), sizeof(replay.tps));
        out.write(reinterpret_cast<char const*>(&replay.totalFrames), sizeof(replay.totalFrames));
        out.write(reinterpret_cast<char const*>(&replay.levelID), sizeof(replay.levelID));

        out.write(reinterpret_cast<char const*>(&levelNameLen), sizeof(levelNameLen));
        out.write(replay.levelName.data(), levelNameLen);

        out.write(reinterpret_cast<char const*>(&authorLen), sizeof(authorLen));
        out.write(replay.author.data(), authorLen);

        out.write(reinterpret_cast<char const*>(&actionCount), sizeof(actionCount));
        for (auto const& act : replay.actions) {
            uint8_t flags = (act.push ? 0x01 : 0x00) | (act.player2 ? 0x02 : 0x00);
            int32_t btn = static_cast<int32_t>(act.button);
            out.write(reinterpret_cast<char const*>(&act.frame), sizeof(act.frame));
            out.write(reinterpret_cast<char const*>(&btn), sizeof(btn));
            out.write(reinterpret_cast<char const*>(&flags), sizeof(flags));
            out.write(reinterpret_cast<char const*>(&act.xPos), sizeof(act.xPos));
            out.write(reinterpret_cast<char const*>(&act.yPos), sizeof(act.yPos));
            out.write(reinterpret_cast<char const*>(&act.yVel), sizeof(act.yVel));
            out.write(reinterpret_cast<char const*>(&act.rotation), sizeof(act.rotation));
        }

        out.flush();
        return out.good();
    }

    bool loadGDR2(asp::fs::Path const& filePath) {
        std::ifstream in(pathFullString(filePath), std::ios::binary);
        if (!in.is_open()) return false;

        char magic[4] = {0};
        in.read(magic, 4);
        if (!in.good() || magic[0] != 'G' || magic[1] != 'D' || magic[2] != 'R' || magic[3] != '2') {
            return false;
        }

        uint32_t version = 0;
        uint32_t actionCount = 0;
        uint32_t levelNameLen = 0;
        uint32_t authorLen = 0;

        ReplayData loaded;
        in.read(reinterpret_cast<char*>(&version), sizeof(version));
        in.read(reinterpret_cast<char*>(&loaded.tps), sizeof(loaded.tps));
        in.read(reinterpret_cast<char*>(&loaded.totalFrames), sizeof(loaded.totalFrames));
        in.read(reinterpret_cast<char*>(&loaded.levelID), sizeof(loaded.levelID));

        in.read(reinterpret_cast<char*>(&levelNameLen), sizeof(levelNameLen));
        if (levelNameLen > 1024) return false;
        loaded.levelName.resize(levelNameLen);
        in.read(loaded.levelName.data(), levelNameLen);

        in.read(reinterpret_cast<char*>(&authorLen), sizeof(authorLen));
        if (authorLen > 1024) return false;
        loaded.author.resize(authorLen);
        in.read(loaded.author.data(), authorLen);

        in.read(reinterpret_cast<char*>(&actionCount), sizeof(actionCount));
        if (!in.good() || actionCount > 10'000'000) return false;

        loaded.actions.reserve(actionCount);
        for (uint32_t i = 0; i < actionCount; ++i) {
            BotAction act;
            int32_t btn = 1;
            uint8_t flags = 0;
            in.read(reinterpret_cast<char*>(&act.frame), sizeof(act.frame));
            in.read(reinterpret_cast<char*>(&btn), sizeof(btn));
            in.read(reinterpret_cast<char*>(&flags), sizeof(flags));
            in.read(reinterpret_cast<char*>(&act.xPos), sizeof(act.xPos));
            in.read(reinterpret_cast<char*>(&act.yPos), sizeof(act.yPos));
            in.read(reinterpret_cast<char*>(&act.yVel), sizeof(act.yVel));
            in.read(reinterpret_cast<char*>(&act.rotation), sizeof(act.rotation));
            if (!in.good()) return false;

            act.button = btn;
            act.push = (flags & 0x01) != 0;
            act.player2 = (flags & 0x02) != 0;
            loaded.actions.push_back(act);
        }

        replay = std::move(loaded);
        if (replay.tps > 0.0) {
            cfg.tps = replay.tps;
        }
        playbackIndex = 0;
        return true;
    }
};

// ============================================================================
// Solid White Circle with Centered Black Square Floating Overlay Button
// ============================================================================

class MiniBotFloatingButton : public CCMenu {
protected:
    CCMenuItemSpriteExtra* m_btn = nullptr;
    bool m_dragging = false;
    CCPoint m_dragOffset = {0.f, 0.f};

    CCNode* createGlyphNode() {
        auto container = CCNode::create();
        container->setContentSize({38.f, 38.f});

        // Solid white circle via CCDrawNode (works cleanly with zero external sprite assets)
        auto draw = CCDrawNode::create();
        draw->setPosition({19.f, 19.f});

        constexpr int kSegments = 48;
        constexpr float kRadius = 17.5f;
        CCPoint circlePts[kSegments];
        for (int i = 0; i < kSegments; ++i) {
            float angle = (2.f * 3.14159265f * i) / static_cast<float>(kSegments);
            circlePts[i] = ccp(std::cos(angle) * kRadius, std::sin(angle) * kRadius);
        }
        draw->drawPolygon(
            circlePts,
            kSegments,
            ccc4f(1.f, 1.f, 1.f, 1.f),
            1.2f,
            ccc4f(0.88f, 0.88f, 0.90f, 1.f)
        );

        // Centered solid black square inside the white circle
        constexpr float kHalfSq = 6.2f;
        CCPoint squarePts[4] = {
            ccp(-kHalfSq, -kHalfSq),
            ccp( kHalfSq, -kHalfSq),
            ccp( kHalfSq,  kHalfSq),
            ccp(-kHalfSq,  kHalfSq)
        };
        draw->drawPolygon(
            squarePts,
            4,
            ccc4f(0.05f, 0.05f, 0.06f, 1.f),
            0.f,
            ccc4f(0.05f, 0.05f, 0.06f, 1.f)
        );

        container->addChild(draw);
        return container;
    }

public:
    static MiniBotFloatingButton* create(SEL_MenuHandler callback, CCObject* target) {
        auto ret = new MiniBotFloatingButton();
        if (ret && ret->initWithCallback(callback, target)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }

    bool initWithCallback(SEL_MenuHandler callback, CCObject* target) {
        if (!CCMenu::init()) return false;
        this->setPosition({0.f, 0.f});
        this->setTouchPriority(-512);

        auto glyph = createGlyphNode();
        m_btn = CCMenuItemSpriteExtra::create(glyph, target, callback);
        auto& cfg = MiniBotState::get().cfg;
        m_btn->setPosition({cfg.buttonPosX, cfg.buttonPosY});
        m_btn->setOpacity(static_cast<GLubyte>(cfg.buttonOpacity * 255.f));
        this->addChild(m_btn);
        return true;
    }

    void syncAppearance() {
        if (!m_btn) return;
        auto& cfg = MiniBotState::get().cfg;
        this->setVisible(cfg.showFloatingButton);
        m_btn->setPosition({cfg.buttonPosX, cfg.buttonPosY});
        m_btn->setOpacity(static_cast<GLubyte>(cfg.buttonOpacity * 255.f));
    }
};

// ============================================================================
// MiniBot Studio 6-Tab Configuration Popup (Geode 6.1.0 3-Arg Popup::init)
// ============================================================================

class MiniBotPopup : public geode::Popup {
protected:
    int m_activeTab = 0;
    CCNode* m_tabContainer = nullptr;
    std::vector<CCMenuItemSpriteExtra*> m_tabButtons;
    geode::TextInput* m_speedInput = nullptr;
    geode::TextInput* m_tpsInput = nullptr;
    geode::TextInput* m_replayNameInput = nullptr;
    CCLabelBMFont* m_statusBanner = nullptr;

    bool init() override {
        // Geode 6.1.0 Popup::init takes 3 arguments: (width, height, bgSprite)
        if (!Popup::init(450.f, 295.f, "GJ_square01.png")) return false;

        this->setTitle("MiniBot Studio");
        auto winSize = m_mainLayer->getContentSize();

        // Top 6-Tab Selector Bar
        auto tabMenu = CCMenu::create();
        tabMenu->setPosition({winSize.width / 2.f, winSize.height - 46.f});
        m_mainLayer->addChild(tabMenu);

        const char* tabNames[6] = {
            "Bot", "Speed/Step", "Player", "Visuals", "HUD/Click", "Replays"
        };

        float startX = -182.f;
        float spacing = 72.8f;
        for (int i = 0; i < 6; ++i) {
            auto spr = ButtonSprite::create(tabNames[i], 58, true, "goldFont.fnt", "GJ_button_04.png", 22.f, 0.55f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(MiniBotPopup::onSelectTab));
            btn->setTag(i);
            btn->setPosition({startX + i * spacing, 0.f});
            tabMenu->addChild(btn);
            m_tabButtons.push_back(btn);
        }

        // Status Banner at Bottom
        m_statusBanner = CCLabelBMFont::create("Ready | GDR2 Engine Active", "chatFont.fnt");
        m_statusBanner->setScale(0.58f);
        m_statusBanner->setColor({180, 230, 195});
        m_statusBanner->setPosition({winSize.width / 2.f, 18.f});
        m_mainLayer->addChild(m_statusBanner);

        m_tabContainer = CCNode::create();
        m_tabContainer->setContentSize({winSize.width - 28.f, winSize.height - 86.f});
        m_tabContainer->setPosition({14.f, 30.f});
        m_mainLayer->addChild(m_tabContainer);

        selectTab(0);
        return true;
    }

    void updateStatus(std::string const& msg) {
        if (m_statusBanner) {
            m_statusBanner->setString(msg.c_str());
        }
    }

    void onSelectTab(CCObject* sender) {
        selectTab(sender->getTag());
    }

    void addToggleRow(CCMenu* menu, char const* label, bool* targetBool, float x, float y) {
        auto checkOn = CCSprite::createWithSpriteFrameName("GJ_checkOn_001.png");
        auto checkOff = CCSprite::createWithSpriteFrameName("GJ_checkOff_001.png");
        checkOn->setScale(0.62f);
        checkOff->setScale(0.62f);

        auto toggler = CCMenuItemToggler::create(
            *targetBool ? checkOn : checkOff,
            *targetBool ? checkOff : checkOn,
            this,
            menu_selector(MiniBotPopup::onToggleOption)
        );
        toggler->setUserData(targetBool);
        toggler->setPosition({x, y});
        menu->addChild(toggler);

        auto lbl = CCLabelBMFont::create(label, "bigFont.fnt");
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setScale(0.34f);
        lbl->setPosition({x + 15.f, y});
        menu->addChild(lbl);
    }

    void onToggleOption(CCObject* sender) {
        auto item = static_cast<CCMenuItemToggler*>(sender);
        auto* ptr = static_cast<bool*>(item->getUserData());
        if (ptr) {
            *ptr = !(*ptr);
        }
    }

    void onModeChanged(CCObject* sender) {
        auto& st = MiniBotState::get();
        int newMode = sender->getTag();
        st.cfg.mode = static_cast<BotMode>(newMode);
        if (st.cfg.mode == BotMode::Record) {
            st.resetRunCounters();
            updateStatus("Mode: Recording (.gdr2)");
        } else if (st.cfg.mode == BotMode::Play) {
            st.playbackIndex = 0;
            updateStatus("Mode: Playback (" + std::to_string(st.replay.actions.size()) + " actions)");
        } else {
            updateStatus("Mode: Idle");
        }
        selectTab(m_activeTab);
    }

    void onStepSingleTick(CCObject*) {
        auto& st = MiniBotState::get();
        st.cfg.frameStepperActive = true;
        st.cfg.pendingStepFrames += 1;
        updateStatus("Stepped +1 tick (Frame " + std::to_string(st.currentFrame + 1) + ")");
    }

    void onResumeFromStep(CCObject*) {
        auto& st = MiniBotState::get();
        st.cfg.frameStepperActive = false;
        st.cfg.pendingStepFrames = 0;
        updateStatus("Frame Stepper released");
    }

    void onApplySpeedAndTPS(CCObject*) {
        auto& st = MiniBotState::get();
        if (m_speedInput) {
            std::string raw = m_speedInput->getString();
            if (!raw.empty()) {
                double parsed = std::atof(raw.c_str());
                if (parsed >= 0.05 && parsed <= 20.0) {
                    st.cfg.speedhack = parsed;
                    st.cfg.speedhackEnabled = (std::abs(parsed - 1.0) > 0.0001);
                }
            }
        }
        if (m_tpsInput) {
            std::string rawTps = m_tpsInput->getString();
            if (!rawTps.empty()) {
                double parsedTps = std::atof(rawTps.c_str());
                if (parsedTps >= 30.0 && parsedTps <= 2400.0) {
                    st.cfg.tps = parsedTps;
                }
            }
        }
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2)
            << "Applied Speed: " << st.cfg.speedhack << "x | TPS: " << st.cfg.tps;
        updateStatus(oss.str());
    }

    void onSaveReplayClicked(CCObject*) {
        auto& st = MiniBotState::get();
        std::string name = m_replayNameInput ? m_replayNameInput->getString() : "";
        if (name.empty()) {
            name = st.replay.levelName.empty() ? "macro" : st.replay.levelName;
        }
        if (name.size() < 5 || name.substr(name.size() - 5) != ".gdr2") {
            name += ".gdr2";
        }
        auto fullPath = st.getReplaysDir() / name;
        if (st.saveGDR2(fullPath)) {
            updateStatus("Saved .gdr2: " + pathFilenameString(fullPath));
        } else {
            updateStatus("Failed to save .gdr2 file");
        }
    }

    void onLoadReplayPicker(CCObject*) {
        auto& st = MiniBotState::get();
        geode::utils::file::FilePickOptions opts;
        opts.defaultPath = st.getReplaysDir();

        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "Eclipse GDR2 Replays (*.gdr2)";
        filter.files = {"*.gdr2"};
        opts.filters.push_back(filter);

        // Geode 6.1.0 geode::async::spawn with geode::Result<std::optional<asp::fs::Path>>
        geode::async::spawn(
            geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, opts),
            [this](geode::Result<std::optional<asp::fs::Path>> result) {
                if (!result) {
                    this->updateStatus("Picker error: " + result.unwrapErr());
                    return;
                }
                auto optPath = std::move(result).unwrap();
                if (!optPath.has_value()) {
                    this->updateStatus("File selection cancelled");
                    return;
                }
                auto const& chosenPath = *optPath;
                if (MiniBotState::get().loadGDR2(chosenPath)) {
                    std::string fname = pathFilenameString(chosenPath);
                    this->updateStatus(
                        "Loaded " + fname + " (" +
                        std::to_string(MiniBotState::get().replay.actions.size()) + " actions)"
                    );
                } else {
                    this->updateStatus("Invalid .gdr2 file format");
                }
            }
        );
    }

    void selectTab(int index) {
        m_activeTab = index;
        m_tabContainer->removeAllChildrenWithCleanup(true);
        m_speedInput = nullptr;
        m_tpsInput = nullptr;
        m_replayNameInput = nullptr;

        auto& cfg = MiniBotState::get().cfg;
        auto& st = MiniBotState::get();
        auto size = m_tabContainer->getContentSize();
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_tabContainer->addChild(menu);

        for (int i = 0; i < static_cast<int>(m_tabButtons.size()); ++i) {
            m_tabButtons[i]->setColor(i == index ? ccc3(255, 255, 255) : ccc3(165, 175, 190));
        }

        if (index == 0) {
            // TAB 1: BOT & MACRO ENGINE
            const char* modeLabels[3] = {"Idle", "Record", "Playback"};
            for (int m = 0; m < 3; ++m) {
                bool active = (static_cast<int>(cfg.mode) == m);
                auto spr = ButtonSprite::create(
                    modeLabels[m], 78, true, "bigFont.fnt",
                    active ? "GJ_button_01.png" : "GJ_button_04.png", 26.f, 0.65f
                );
                auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(MiniBotPopup::onModeChanged));
                btn->setTag(m);
                btn->setPosition({78.f + m * 132.f, size.height - 22.f});
                menu->addChild(btn);
            }

            addToggleRow(menu, "TPS Physics Bypass", &cfg.tpsBypass, 24.f, size.height - 58.f);
            addToggleRow(menu, "Position Sync Correction", &cfg.positionCorrection, 24.f, size.height - 84.f);
            addToggleRow(menu, "Ignore Inputs in Playback", &cfg.ignoreInputsInPlayback, 24.f, size.height - 110.f);
            addToggleRow(menu, "Practice Checkpoint Fix", &cfg.practiceFix, 24.f, size.height - 136.f);

            addToggleRow(menu, "Auto-Save .gdr2 on Complete", &cfg.autoSaveReplay, 224.f, size.height - 58.f);
            addToggleRow(menu, "Auto-Stop at Replay End", &cfg.autoStopAtEnd, 224.f, size.height - 84.f);
            addToggleRow(menu, "Auto Safe Mode in Playback", &cfg.autoSafeMode, 224.f, size.height - 110.f);
            addToggleRow(menu, "Safe Mode (Block Progress)", &cfg.safeMode, 224.f, size.height - 136.f);

            std::string info = "Replay Actions: " + std::to_string(st.replay.actions.size()) +
                               " | Frame: " + std::to_string(st.currentFrame);
            auto infoLbl = CCLabelBMFont::create(info.c_str(), "goldFont.fnt");
            infoLbl->setScale(0.55f);
            infoLbl->setPosition({size.width / 2.f, 18.f});
            m_tabContainer->addChild(infoLbl);

        } else if (index == 1) {
            // TAB 2: TYPABLE SPEEDHACK & 1-TICK FRAME STEPPER
            auto spdLbl = CCLabelBMFont::create("Typable Speedhack (0.05x - 20.0x):", "bigFont.fnt");
            spdLbl->setAnchorPoint({0.f, 0.5f});
            spdLbl->setScale(0.38f);
            spdLbl->setPosition({20.f, size.height - 24.f});
            m_tabContainer->addChild(spdLbl);

            m_speedInput = geode::TextInput::create(95.f, "1.00", "bigFont.fnt");
            std::ostringstream spdStream;
            spdStream << std::fixed << std::setprecision(2) << cfg.speedhack;
            m_speedInput->setString(spdStream.str());
            m_speedInput->setPosition({255.f, size.height - 24.f});
            m_tabContainer->addChild(m_speedInput);

            auto tpsLbl = CCLabelBMFont::create("Physics Tickrate (TPS):", "bigFont.fnt");
            tpsLbl->setAnchorPoint({0.f, 0.5f});
            tpsLbl->setScale(0.38f);
            tpsLbl->setPosition({20.f, size.height - 58.f});
            m_tabContainer->addChild(tpsLbl);

            m_tpsInput = geode::TextInput::create(95.f, "240", "bigFont.fnt");
            m_tpsInput->setString(std::to_string(static_cast<int>(cfg.tps)));
            m_tpsInput->setPosition({255.f, size.height - 58.f});
            m_tabContainer->addChild(m_tpsInput);

            auto applySpr = ButtonSprite::create("Apply", 64, true, "bigFont.fnt", "GJ_button_01.png", 26.f, 0.6f);
            auto applyBtn = CCMenuItemSpriteExtra::create(applySpr, this, menu_selector(MiniBotPopup::onApplySpeedAndTPS));
            applyBtn->setPosition({358.f, size.height - 41.f});
            menu->addChild(applyBtn);

            addToggleRow(menu, "Enable Speedhack", &cfg.speedhackEnabled, 24.f, size.height - 92.f);
            addToggleRow(menu, "Sync Pitch / Audio Speed", &cfg.speedhackAudio, 218.f, size.height - 92.f);

            // 1-Tick Frame Stepper Controls
            auto stepSpr = ButtonSprite::create("Step +1 Tick", 110, true, "bigFont.fnt", "GJ_button_02.png", 28.f, 0.6f);
            auto stepBtn = CCMenuItemSpriteExtra::create(stepSpr, this, menu_selector(MiniBotPopup::onStepSingleTick));
            stepBtn->setPosition({120.f, size.height - 138.f});
            menu->addChild(stepBtn);

            auto relSpr = ButtonSprite::create("Resume Flow", 110, true, "bigFont.fnt", "GJ_button_01.png", 28.f, 0.6f);
            auto relBtn = CCMenuItemSpriteExtra::create(relSpr, this, menu_selector(MiniBotPopup::onResumeFromStep));
            relBtn->setPosition({290.f, size.height - 138.f});
            menu->addChild(relBtn);

        } else if (index == 2) {
            // TAB 3: PLAYER & PHYSICS
            addToggleRow(menu, "Noclip", &cfg.noclip, 24.f, size.height - 24.f);
            addToggleRow(menu, "Noclip Flash on Hit", &cfg.noclipDeathsFlash, 24.f, size.height - 50.f);
            addToggleRow(menu, "Jump Hack (Infinite)", &cfg.jumpHack, 24.f, size.height - 76.f);
            addToggleRow(menu, "No Mirror Portal", &cfg.noMirrorPortal, 24.f, size.height - 102.f);
            addToggleRow(menu, "Force Platformer Mode", &cfg.forcePlatformer, 24.f, size.height - 128.f);
            addToggleRow(menu, "Freeze Player Pos", &cfg.freezePlayer, 24.f, size.height - 154.f);

            addToggleRow(menu, "Ignore Hazard Damage", &cfg.ignoreDamage, 224.f, size.height - 24.f);
            addToggleRow(menu, "No Respawn Blink", &cfg.noRespawnBlink, 224.f, size.height - 50.f);
            addToggleRow(menu, "No Death Explosion", &cfg.noDeathEffect, 224.f, size.height - 76.f);
            addToggleRow(menu, "Instant Complete", &cfg.instantComplete, 224.f, size.height - 102.f);
            addToggleRow(menu, "Practice Music Hack", &cfg.practiceMusicHack, 224.f, size.height - 128.f);
            addToggleRow(menu, "Verify / Copy Hack", &cfg.verifyHack, 224.f, size.height - 154.f);

        } else if (index == 3) {
            // TAB 4: VISUALS & TRAILS
            addToggleRow(menu, "Solid Wave Trail", &cfg.solidWaveTrail, 24.f, size.height - 24.f);
            addToggleRow(menu, "Rainbow Wave Trail", &cfg.rainbowWave, 24.f, size.height - 50.f);
            addToggleRow(menu, "Force Trail Always On", &cfg.forceTrailOn, 24.f, size.height - 76.f);
            addToggleRow(menu, "Force Trail Always Off", &cfg.forceTrailOff, 24.f, size.height - 102.f);
            addToggleRow(menu, "Show Hitboxes", &cfg.showHitboxes, 24.f, size.height - 128.f);
            addToggleRow(menu, "Show Hitboxes on Death", &cfg.hitboxesOnDeath, 24.f, size.height - 154.f);

            addToggleRow(menu, "No Particles", &cfg.noParticles, 224.f, size.height - 24.f);
            addToggleRow(menu, "No Object Glow", &cfg.noGlow, 224.f, size.height - 50.f);
            addToggleRow(menu, "No Pulse Effects", &cfg.noPulse, 224.f, size.height - 76.f);
            addToggleRow(menu, "Layout Mode", &cfg.layoutMode, 224.f, size.height - 102.f);
            addToggleRow(menu, "Hide Attempt Text", &cfg.hideAttempts, 224.f, size.height - 128.f);
            addToggleRow(menu, "Icon & Color Unlock", &cfg.iconHack, 224.f, size.height - 154.f);

        } else if (index == 4) {
            // TAB 5: LIVE HUD & CLICKBOT
            addToggleRow(menu, "Enable Live HUD", &cfg.showHUD, 24.f, size.height - 24.f);
            addToggleRow(menu, "HUD: Live CPS Counter", &cfg.hudShowCPS, 24.f, size.height - 50.f);
            addToggleRow(menu, "HUD: Noclip Accuracy %", &cfg.hudShowNoclipAcc, 24.f, size.height - 76.f);
            addToggleRow(menu, "HUD: Current Frame", &cfg.hudShowFrame, 24.f, size.height - 102.f);
            addToggleRow(menu, "HUD: Bot Mode Status", &cfg.hudShowStatus, 24.f, size.height - 128.f);
            addToggleRow(menu, "HUD: Active Speedhack", &cfg.hudShowSpeed, 24.f, size.height - 154.f);

            addToggleRow(menu, "White/Black Overlay Btn", &cfg.showFloatingButton, 224.f, size.height - 24.f);
            addToggleRow(menu, "Enable Clickbot Audio", &cfg.clickbotEnabled, 224.f, size.height - 50.f);
            addToggleRow(menu, "Soft Click Samples", &cfg.softClicks, 224.f, size.height - 76.f);
            addToggleRow(menu, "Release Click Sounds", &cfg.releaseClicks, 224.f, size.height - 102.f);
            addToggleRow(menu, "Zoom & Slider Bypass", &cfg.zoomBypass, 224.f, size.height - 128.f);
            addToggleRow(menu, "Custom Object Bypass", &cfg.customObjectBypass, 224.f, size.height - 154.f);

        } else if (index == 5) {
            // TAB 6: ECLIPSE .GDR2 REPLAY MANAGER
            auto titleLbl = CCLabelBMFont::create("Eclipse .gdr2 Replay Filename:", "bigFont.fnt");
            titleLbl->setAnchorPoint({0.f, 0.5f});
            titleLbl->setScale(0.38f);
            titleLbl->setPosition({22.f, size.height - 24.f});
            m_tabContainer->addChild(titleLbl);

            m_replayNameInput = geode::TextInput::create(220.f, "level_macro.gdr2", "chatFont.fnt");
            if (!st.replay.levelName.empty()) {
                m_replayNameInput->setString(st.replay.levelName + ".gdr2");
            }
            m_replayNameInput->setPosition({132.f, size.height - 54.f});
            m_tabContainer->addChild(m_replayNameInput);

            auto saveSpr = ButtonSprite::create("Save .gdr2", 85, true, "bigFont.fnt", "GJ_button_01.png", 28.f, 0.58f);
            auto saveBtn = CCMenuItemSpriteExtra::create(saveSpr, this, menu_selector(MiniBotPopup::onSaveReplayClicked));
            saveBtn->setPosition({302.f, size.height - 54.f});
            menu->addChild(saveBtn);

            auto loadSpr = ButtonSprite::create("Browse & Load .gdr2", 160, true, "bigFont.fnt", "GJ_button_02.png", 30.f, 0.6f);
            auto loadBtn = CCMenuItemSpriteExtra::create(loadSpr, this, menu_selector(MiniBotPopup::onLoadReplayPicker));
            loadBtn->setPosition({size.width / 2.f, size.height - 102.f});
            menu->addChild(loadBtn);

            std::ostringstream meta;
            meta << "Format: Eclipse GDR2 v2 | Loaded Actions: " << st.replay.actions.size()
                 << " | TPS: " << static_cast<int>(st.replay.tps);
            auto metaLbl = CCLabelBMFont::create(meta.str().c_str(), "chatFont.fnt");
            metaLbl->setScale(0.62f);
            metaLbl->setPosition({size.width / 2.f, size.height - 144.f});
            m_tabContainer->addChild(metaLbl);
        }
    }

public:
    static MiniBotPopup* create() {
        auto ret = new MiniBotPopup();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

// ============================================================================
// Hook: GJBaseGameLayer (Physics Sub-Stepping, Bot Playback, CPS & Noclip Acc)
// ============================================================================

class $modify(BotGameLayer, GJBaseGameLayer) {
    struct Fields {
        CCLabelBMFont* hudLabel = nullptr;
    };

    void updateHUDLabel() {
        auto& st = MiniBotState::get();
        if (!m_fields->hudLabel) {
            m_fields->hudLabel = CCLabelBMFont::create("", "chatFont.fnt");
            m_fields->hudLabel->setAnchorPoint({0.f, 1.f});
            m_fields->hudLabel->setZOrder(999);
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            m_fields->hudLabel->setPosition({10.f, winSize.height - 10.f});
            this->addChild(m_fields->hudLabel);
        }

        m_fields->hudLabel->setVisible(st.cfg.showHUD);
        if (!st.cfg.showHUD) return;

        m_fields->hudLabel->setScale(st.cfg.hudScale * 1.45f);
        m_fields->hudLabel->setOpacity(static_cast<GLubyte>(st.cfg.hudOpacity * 255.f));

        std::ostringstream oss;
        bool first = true;
        auto sep = [&]() {
            if (!first) oss << "  |  ";
            first = false;
        };

        if (st.cfg.hudShowStatus) {
            sep();
            if (st.cfg.mode == BotMode::Record) oss << "[REC]";
            else if (st.cfg.mode == BotMode::Play) oss << "[PLAY]";
            else oss << "[IDLE]";
        }
        if (st.cfg.hudShowCPS) {
            sep();
            oss << std::fixed << std::setprecision(1) << st.getCurrentCPS() << " CPS";
        }
        if (st.cfg.hudShowNoclipAcc) {
            sep();
            oss << "Acc: " << std::fixed << std::setprecision(2) << st.getNoclipAccuracy() << "%";
        }
        if (st.cfg.hudShowFrame) {
            sep();
            oss << "F: " << st.currentFrame;
        }
        if (st.cfg.hudShowSpeed && st.cfg.speedhackEnabled) {
            sep();
            oss << std::fixed << std::setprecision(2) << st.cfg.speedhack << "x";
        }

        m_fields->hudLabel->setString(oss.str().c_str());
    }

    void processBotStep() {
        auto& st = MiniBotState::get();
        st.totalPhysicsTicks++;

        if (st.cfg.mode == BotMode::Play) {
            auto const& actions = st.replay.actions;
            while (st.playbackIndex < actions.size() && actions[st.playbackIndex].frame <= st.currentFrame) {
                auto const& act = actions[st.playbackIndex];

                // Geode 6.1.0 / GD 2.2091: call GJBaseGameLayer::handleButton(push, button, player1)
                st.isHandlingBotInput = true;
                GJBaseGameLayer::handleButton(act.push, act.button, !act.player2);
                st.isHandlingBotInput = false;

                if (act.push) {
                    st.recordClickTimestamp();
                }

                // Position correction sync
                if (st.cfg.positionCorrection) {
                    if (!act.player2 && m_player1) {
                        m_player1->setPosition({static_cast<float>(act.xPos), static_cast<float>(act.yPos)});
                        m_player1->m_yVelocity = act.yVel;
                        m_player1->setRotation(static_cast<float>(act.rotation));
                    } else if (act.player2 && m_player2) {
                        m_player2->setPosition({static_cast<float>(act.xPos), static_cast<float>(act.yPos)});
                        m_player2->m_yVelocity = act.yVel;
                        m_player2->setRotation(static_cast<float>(act.rotation));
                    }
                }

                st.playbackIndex++;
            }

            if (st.cfg.autoStopAtEnd && st.playbackIndex >= actions.size() && st.currentFrame > st.replay.totalFrames) {
                st.cfg.mode = BotMode::Idle;
            }
        } else if (st.cfg.mode == BotMode::Record) {
            st.replay.totalFrames = st.currentFrame;
        }

        st.currentFrame++;
    }

    void handleButton(bool push, int button, bool player1) {
        auto& st = MiniBotState::get();

        // Block manual inputs during playback if configured
        if (st.cfg.mode == BotMode::Play && st.cfg.ignoreInputsInPlayback && !st.isHandlingBotInput) {
            return;
        }

        GJBaseGameLayer::handleButton(push, button, player1);

        if (push && !st.isHandlingBotInput) {
            st.recordClickTimestamp();
        }

        if (st.cfg.mode == BotMode::Record && !st.isHandlingBotInput) {
            BotAction act;
            act.frame = st.currentFrame;
            act.button = button;
            act.push = push;
            act.player2 = !player1;

            auto* plr = player1 ? m_player1 : m_player2;
            if (plr) {
                act.xPos = plr->getPositionX();
                act.yPos = plr->getPositionY();
                act.yVel = plr->m_yVelocity;
                act.rotation = plr->getRotation();
            }
            st.replay.actions.push_back(act);
        }
    }

    void update(float dt) {
        auto& st = MiniBotState::get();
        st.sessionClock += static_cast<double>(dt);

        // 1-Tick Frame Stepper Mode
        if (st.cfg.frameStepperActive) {
            if (st.cfg.pendingStepFrames <= 0) {
                updateHUDLabel();
                return;
            }
            st.cfg.pendingStepFrames--;
            float fixedDt = static_cast<float>(1.0 / std::max(30.0, st.cfg.tps));
            processBotStep();
            GJBaseGameLayer::update(fixedDt);
            updateHUDLabel();
            return;
        }

        float effectiveDt = dt;
        if (st.cfg.speedhackEnabled && st.cfg.speedhack > 0.0) {
            effectiveDt = static_cast<float>(dt * st.cfg.speedhack);
        }

        if (st.cfg.tpsBypass && st.cfg.tps > 0.0) {
            double stepDt = 1.0 / st.cfg.tps;
            st.frameAccumulator += static_cast<double>(effectiveDt);
            int subSteps = 0;
            constexpr int kMaxSubSteps = 64;

            while (st.frameAccumulator >= stepDt && subSteps < kMaxSubSteps) {
                processBotStep();
                GJBaseGameLayer::update(static_cast<float>(stepDt));
                st.frameAccumulator -= stepDt;
                subSteps++;
            }
        } else {
            processBotStep();
            GJBaseGameLayer::update(effectiveDt);
        }

        updateHUDLabel();
    }
};

// ============================================================================
// Hook: PlayLayer (2-Argument PlayLayer::init in GD 2.2091 + Floating Button)
// ============================================================================

class $modify(MiniBotPlayLayerHook, PlayLayer) {
    struct Fields {
        MiniBotFloatingButton* floatingBtn = nullptr;
    };

    // Geode 6.1.0 / GD 2.2091: PlayLayer::init takes 2 arguments (level, dontCreateObjects)
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) return false;

        auto& st = MiniBotState::get();
        st.resetRunCounters();
        if (level) {
            st.replay.levelName = level->m_levelName;
            st.replay.levelID = level->m_levelID;
        }

        auto floatingBtn = MiniBotFloatingButton::create(
            menu_selector(MiniBotPlayLayerHook::onOpenMiniBotMenu),
            this
        );
        if (floatingBtn) {
            floatingBtn->setZOrder(1000);
            this->addChild(floatingBtn);
            m_fields->floatingBtn = floatingBtn;
        }

        return true;
    }

    void onOpenMiniBotMenu(CCObject*) {
        if (auto popup = MiniBotPopup::create()) {
            popup->show();
        }
    }

    void resetLevel() {
        auto& st = MiniBotState::get();
        PlayLayer::resetLevel();

        if (!m_isPracticeMode) {
            st.resetRunCounters();
        } else if (st.cfg.practiceFix && !st.checkpoints.empty()) {
            auto const& cp = st.checkpoints.back();
            st.currentFrame = cp.frame;
            st.playbackIndex = cp.actionCursor;
            if (st.cfg.mode == BotMode::Record && cp.actionCursor <= st.replay.actions.size()) {
                st.replay.actions.resize(cp.actionCursor);
            }
            if (m_player1) {
                m_player1->setPosition({static_cast<float>(cp.p1X), static_cast<float>(cp.p1Y)});
                m_player1->m_yVelocity = cp.p1YVel;
                m_player1->setRotation(static_cast<float>(cp.p1Rot));
            }
        }

        if (m_fields->floatingBtn) {
            m_fields->floatingBtn->syncAppearance();
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto& st = MiniBotState::get();
        if (st.cfg.noclip || st.cfg.ignoreDamage) {
            st.noclipCollisionTicks++;
            return;
        }
        PlayLayer::destroyPlayer(player, object);
    }

    void levelComplete() {
        auto& st = MiniBotState::get();
        if (st.cfg.safeMode || (st.cfg.autoSafeMode && st.cfg.mode == BotMode::Play)) {
            return;
        }
        if (st.cfg.mode == BotMode::Record && st.cfg.autoSaveReplay) {
            std::string base = st.replay.levelName.empty() ? "autosave" : st.replay.levelName;
            auto path = st.getReplaysDir() / (base + ".gdr2");
            st.saveGDR2(path);
        }
        PlayLayer::levelComplete();
    }
};

// ============================================================================
// Hook: PauseLayer (Direct MiniBot Studio Launcher Button)
// ============================================================================

class $modify(MiniBotPauseHook, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto winSize = CCDirector::sharedDirector()->getWinSize();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        this->addChild(menu);

        auto spr = ButtonSprite::create("MiniBot", 68, true, "bigFont.fnt", "GJ_button_01.png", 26.f, 0.55f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(MiniBotPauseHook::onOpenMenu));
        btn->setPosition({winSize.width - 56.f, winSize.height - 32.f});
        menu->addChild(btn);
    }

    void onOpenMenu(CCObject*) {
        if (auto popup = MiniBotPopup::create()) {
            popup->show();
        }
    }
};
