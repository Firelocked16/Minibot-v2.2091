#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/UILayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>

#include <asp/fs.hpp>
#include <matjson.hpp>

#include <vector>
#include <string>
#include <string_view>
#include <fstream>
#include <sstream>
#include <cmath>
#include <algorithm>
#include <optional>
#include <cstdint>

using namespace geode::prelude;

// ============================================================================
// Safe Path & Directory Helpers (asp::fs / Geode 6.1.0 / GD 2.2091)
// ============================================================================

static std::string pathToString(asp::fs::Path const& path) {
    auto sv = path.native();
    return std::string(sv.data(), sv.size());
}

static std::string pathFilenameString(asp::fs::Path const& path) {
    std::optional<asp::fs::PathView> optName = path.filename();
    if (!optName.has_value()) {
        return "";
    }
    std::string_view sv = optName->native();
    return std::string(sv.data(), sv.size());
}

static std::string pathStemString(asp::fs::Path const& path) {
    std::optional<asp::fs::PathView> optStem = path.stem();
    if (!optStem.has_value()) {
        return "";
    }
    std::string_view sv = optStem->native();
    return std::string(sv.data(), sv.size());
}

static void ensureDirectoryExists(asp::fs::Path const& dir) {
    auto res = geode::utils::file::createDirectoryAll(dir);
    (void)res;
}

static void ensureParentDirectoryExists(asp::fs::Path const& filePath) {
    if (auto p = filePath.parent()) {
        ensureDirectoryExists(asp::fs::Path(*p));
    }
}

// ============================================================================
// Data Structures & Eclipse .gdr2 / JSON Replay Model
// ============================================================================

enum class BotMode {
    Disabled = 0,
    Record = 1,
    Playback = 2
};

struct ReplayAction {
    uint64_t frame = 0;
    int button = 1;       // 1 = Jump/Primary, 2 = Left, 3 = Right
    bool down = true;
    bool player2 = false;
    double xPos = 0.0;
    double yPos = 0.0;
    double yVel = 0.0;
    float rotation = 0.0f;
};

struct FrameCheckpoint {
    uint64_t frame = 0;
    double p1X = 0.0;
    double p1Y = 0.0;
    double p1YVel = 0.0;
    float p1Rot = 0.0f;
    bool p1UpsideDown = false;
    double p2X = 0.0;
    double p2Y = 0.0;
    double p2YVel = 0.0;
    float p2Rot = 0.0f;
    bool p2UpsideDown = false;
    size_t actionCursor = 0;
};

struct MiniBotConfig {
    // 1. Macro & Playback
    BotMode mode = BotMode::Disabled;
    std::string activeMacroName = "default_macro";
    int targetTPS = 240;
    bool accuracyCorrection = true;
    bool dualPlayerSync = true;
    bool autoSaveOnComplete = true;
    bool ignoreInputsOnPlayback = true;
    bool loopPlayback = false;

    // 2. Speedhack & Frame Stepper
    float speedhack = 1.0f;
    bool speedhackEnabled = false;
    bool audioPitchSync = false;
    bool frameStepperEnabled = false;
    bool stepRequested = false;
    int stepBatchSize = 1;
    bool classicPhysicsLock = true;
    bool deltaClamp = true;

    // 3. Practice & Checkpoints
    bool checkpointFix = true;
    bool autoCheckpointOnOrb = false;
    bool autoCheckpointOnPortal = false;
    int checkpointIntervalFrames = 240;
    bool autoIntervalCheckpoints = false;
    bool keepCheckpointsOnExit = false;
    bool instantRespawn = true;
    float respawnDelay = 0.15f;

    // 4. Noclip & Physics Assists
    bool noclip = false;
    bool noclipP1Only = false;
    bool noclipFlashOnHit = true;
    float noclipFlashOpacity = 0.25f;
    bool safeMode = true;
    bool antiCheatBypass = true;
    bool hitboxMultiplierToggle = false;
    float hitboxScale = 1.0f;

    // 5. Visuals & Hitboxes
    bool showHitboxes = false;
    bool showHitboxesOnDeath = true;
    bool showPlayerTrail = false;
    bool hideAttemptText = false;
    bool hidePracticeButtons = false;
    bool disablePulse = false;
    bool disableParticles = false;
    float hitboxLineWidth = 1.5f;

    // 6. HUD & Trigger Button
    bool showCPSHud = true;
    bool showNoclipHud = true;
    bool showFrameHud = true;
    bool showSpeedHud = false;
    float hudOpacity = 0.85f;
    float hudScale = 1.0f;
    bool showTriggerCircle = true;
    float triggerScale = 1.0f;
    float triggerOpacity = 0.90f;
};

struct StudioState {
    MiniBotConfig cfg;
    std::vector<ReplayAction> actions;
    std::vector<FrameCheckpoint> checkpoints;

    uint64_t currentFrame = 0;
    size_t playbackCursor = 0;
    double physicsAccumulator = 0.0;

    // Live Telemetry
    uint64_t totalPhysicsFrames = 0;
    uint64_t noclipCollisionFrames = 0;
    bool currentlyColliding = false;
    std::vector<double> recentClickTimestamps;
    double elapsedSessionSeconds = 0.0;

    bool buttonHeld[2][4] = {{false}};

    asp::fs::Path getMacrosDir() const {
        return Mod::get()->getSaveDir() / "macros";
    }

    asp::fs::Path getConfigPath() const {
        return Mod::get()->getSaveDir() / "minibot_config.json";
    }

    void resetRuntimeCounters() {
        currentFrame = 0;
        playbackCursor = 0;
        physicsAccumulator = 0.0;
        totalPhysicsFrames = 0;
        noclipCollisionFrames = 0;
        currentlyColliding = false;
        recentClickTimestamps.clear();
        for (int p = 0; p < 2; ++p) {
            for (int b = 0; b < 4; ++b) {
                buttonHeld[p][b] = false;
            }
        }
    }

    void recordClickTimestamp() {
        recentClickTimestamps.push_back(elapsedSessionSeconds);
    }

    int computeLiveCPS() {
        double cutoff = elapsedSessionSeconds - 1.0;
        while (!recentClickTimestamps.empty() && recentClickTimestamps.front() < cutoff) {
            recentClickTimestamps.erase(recentClickTimestamps.begin());
        }
        return static_cast<int>(recentClickTimestamps.size());
    }

    double computeNoclipAccuracy() const {
        if (totalPhysicsFrames == 0) return 100.0;
        uint64_t cleanFrames = totalPhysicsFrames > noclipCollisionFrames
            ? (totalPhysicsFrames - noclipCollisionFrames)
            : 0;
        return (static_cast<double>(cleanFrames) / static_cast<double>(totalPhysicsFrames)) * 100.0;
    }

    void saveConfig() const {
        auto path = getConfigPath();
        ensureParentDirectoryExists(path);
        matjson::Value root = matjson::Value::object();
        root["targetTPS"] = cfg.targetTPS;
        root["accuracyCorrection"] = cfg.accuracyCorrection;
        root["dualPlayerSync"] = cfg.dualPlayerSync;
        root["autoSaveOnComplete"] = cfg.autoSaveOnComplete;
        root["ignoreInputsOnPlayback"] = cfg.ignoreInputsOnPlayback;
        root["loopPlayback"] = cfg.loopPlayback;
        root["speedhack"] = static_cast<double>(cfg.speedhack);
        root["speedhackEnabled"] = cfg.speedhackEnabled;
        root["audioPitchSync"] = cfg.audioPitchSync;
        root["classicPhysicsLock"] = cfg.classicPhysicsLock;
        root["deltaClamp"] = cfg.deltaClamp;
        root["checkpointFix"] = cfg.checkpointFix;
        root["autoCheckpointOnOrb"] = cfg.autoCheckpointOnOrb;
        root["autoCheckpointOnPortal"] = cfg.autoCheckpointOnPortal;
        root["checkpointIntervalFrames"] = cfg.checkpointIntervalFrames;
        root["autoIntervalCheckpoints"] = cfg.autoIntervalCheckpoints;
        root["keepCheckpointsOnExit"] = cfg.keepCheckpointsOnExit;
        root["instantRespawn"] = cfg.instantRespawn;
        root["respawnDelay"] = static_cast<double>(cfg.respawnDelay);
        root["noclip"] = cfg.noclip;
        root["noclipP1Only"] = cfg.noclipP1Only;
        root["noclipFlashOnHit"] = cfg.noclipFlashOnHit;
        root["noclipFlashOpacity"] = static_cast<double>(cfg.noclipFlashOpacity);
        root["safeMode"] = cfg.safeMode;
        root["antiCheatBypass"] = cfg.antiCheatBypass;
        root["hitboxMultiplierToggle"] = cfg.hitboxMultiplierToggle;
        root["hitboxScale"] = static_cast<double>(cfg.hitboxScale);
        root["showHitboxes"] = cfg.showHitboxes;
        root["showHitboxesOnDeath"] = cfg.showHitboxesOnDeath;
        root["showPlayerTrail"] = cfg.showPlayerTrail;
        root["hideAttemptText"] = cfg.hideAttemptText;
        root["hidePracticeButtons"] = cfg.hidePracticeButtons;
        root["disablePulse"] = cfg.disablePulse;
        root["disableParticles"] = cfg.disableParticles;
        root["hitboxLineWidth"] = static_cast<double>(cfg.hitboxLineWidth);
        root["showCPSHud"] = cfg.showCPSHud;
        root["showNoclipHud"] = cfg.showNoclipHud;
        root["showFrameHud"] = cfg.showFrameHud;
        root["showSpeedHud"] = cfg.showSpeedHud;
        root["hudOpacity"] = static_cast<double>(cfg.hudOpacity);
        root["hudScale"] = static_cast<double>(cfg.hudScale);
        root["showTriggerCircle"] = cfg.showTriggerCircle;
        root["triggerScale"] = static_cast<double>(cfg.triggerScale);
        root["triggerOpacity"] = static_cast<double>(cfg.triggerOpacity);

        std::ofstream out(pathToString(path), std::ios::binary);
        if (out.is_open()) {
            out << root.dump(4);
        }
    }

    void loadConfig() {
        auto path = getConfigPath();
        std::ifstream in(pathToString(path), std::ios::binary);
        if (!in.is_open()) return;
        std::stringstream ss;
        ss << in.rdbuf();
        auto parsed = matjson::parse(ss.str());
        if (!parsed.isOk()) return;
        auto& root = parsed.unwrap();
        if (root.contains("targetTPS")) cfg.targetTPS = root["targetTPS"].asInt().unwrapOr(240);
        if (root.contains("accuracyCorrection")) cfg.accuracyCorrection = root["accuracyCorrection"].asBool().unwrapOr(true);
        if (root.contains("dualPlayerSync")) cfg.dualPlayerSync = root["dualPlayerSync"].asBool().unwrapOr(true);
        if (root.contains("autoSaveOnComplete")) cfg.autoSaveOnComplete = root["autoSaveOnComplete"].asBool().unwrapOr(true);
        if (root.contains("ignoreInputsOnPlayback")) cfg.ignoreInputsOnPlayback = root["ignoreInputsOnPlayback"].asBool().unwrapOr(true);
        if (root.contains("loopPlayback")) cfg.loopPlayback = root["loopPlayback"].asBool().unwrapOr(false);
        if (root.contains("speedhack")) cfg.speedhack = static_cast<float>(root["speedhack"].asDouble().unwrapOr(1.0));
        if (root.contains("speedhackEnabled")) cfg.speedhackEnabled = root["speedhackEnabled"].asBool().unwrapOr(false);
        if (root.contains("audioPitchSync")) cfg.audioPitchSync = root["audioPitchSync"].asBool().unwrapOr(false);
        if (root.contains("classicPhysicsLock")) cfg.classicPhysicsLock = root["classicPhysicsLock"].asBool().unwrapOr(true);
        if (root.contains("deltaClamp")) cfg.deltaClamp = root["deltaClamp"].asBool().unwrapOr(true);
        if (root.contains("checkpointFix")) cfg.checkpointFix = root["checkpointFix"].asBool().unwrapOr(true);
        if (root.contains("autoCheckpointOnOrb")) cfg.autoCheckpointOnOrb = root["autoCheckpointOnOrb"].asBool().unwrapOr(false);
        if (root.contains("autoCheckpointOnPortal")) cfg.autoCheckpointOnPortal = root["autoCheckpointOnPortal"].asBool().unwrapOr(false);
        if (root.contains("checkpointIntervalFrames")) cfg.checkpointIntervalFrames = root["checkpointIntervalFrames"].asInt().unwrapOr(240);
        if (root.contains("autoIntervalCheckpoints")) cfg.autoIntervalCheckpoints = root["autoIntervalCheckpoints"].asBool().unwrapOr(false);
        if (root.contains("keepCheckpointsOnExit")) cfg.keepCheckpointsOnExit = root["keepCheckpointsOnExit"].asBool().unwrapOr(false);
        if (root.contains("instantRespawn")) cfg.instantRespawn = root["instantRespawn"].asBool().unwrapOr(true);
        if (root.contains("respawnDelay")) cfg.respawnDelay = static_cast<float>(root["respawnDelay"].asDouble().unwrapOr(0.15));
        if (root.contains("noclip")) cfg.noclip = root["noclip"].asBool().unwrapOr(false);
        if (root.contains("noclipP1Only")) cfg.noclipP1Only = root["noclipP1Only"].asBool().unwrapOr(false);
        if (root.contains("noclipFlashOnHit")) cfg.noclipFlashOnHit = root["noclipFlashOnHit"].asBool().unwrapOr(true);
        if (root.contains("noclipFlashOpacity")) cfg.noclipFlashOpacity = static_cast<float>(root["noclipFlashOpacity"].asDouble().unwrapOr(0.25));
        if (root.contains("safeMode")) cfg.safeMode = root["safeMode"].asBool().unwrapOr(true);
        if (root.contains("antiCheatBypass")) cfg.antiCheatBypass = root["antiCheatBypass"].asBool().unwrapOr(true);
        if (root.contains("hitboxMultiplierToggle")) cfg.hitboxMultiplierToggle = root["hitboxMultiplierToggle"].asBool().unwrapOr(false);
        if (root.contains("hitboxScale")) cfg.hitboxScale = static_cast<float>(root["hitboxScale"].asDouble().unwrapOr(1.0));
        if (root.contains("showHitboxes")) cfg.showHitboxes = root["showHitboxes"].asBool().unwrapOr(false);
        if (root.contains("showHitboxesOnDeath")) cfg.showHitboxesOnDeath = root["showHitboxesOnDeath"].asBool().unwrapOr(true);
        if (root.contains("showPlayerTrail")) cfg.showPlayerTrail = root["showPlayerTrail"].asBool().unwrapOr(false);
        if (root.contains("hideAttemptText")) cfg.hideAttemptText = root["hideAttemptText"].asBool().unwrapOr(false);
        if (root.contains("hidePracticeButtons")) cfg.hidePracticeButtons = root["hidePracticeButtons"].asBool().unwrapOr(false);
        if (root.contains("disablePulse")) cfg.disablePulse = root["disablePulse"].asBool().unwrapOr(false);
        if (root.contains("disableParticles")) cfg.disableParticles = root["disableParticles"].asBool().unwrapOr(false);
        if (root.contains("hitboxLineWidth")) cfg.hitboxLineWidth = static_cast<float>(root["hitboxLineWidth"].asDouble().unwrapOr(1.5));
        if (root.contains("showCPSHud")) cfg.showCPSHud = root["showCPSHud"].asBool().unwrapOr(true);
        if (root.contains("showNoclipHud")) cfg.showNoclipHud = root["showNoclipHud"].asBool().unwrapOr(true);
        if (root.contains("showFrameHud")) cfg.showFrameHud = root["showFrameHud"].asBool().unwrapOr(true);
        if (root.contains("showSpeedHud")) cfg.showSpeedHud = root["showSpeedHud"].asBool().unwrapOr(false);
        if (root.contains("hudOpacity")) cfg.hudOpacity = static_cast<float>(root["hudOpacity"].asDouble().unwrapOr(0.85));
        if (root.contains("hudScale")) cfg.hudScale = static_cast<float>(root["hudScale"].asDouble().unwrapOr(1.0));
        if (root.contains("showTriggerCircle")) cfg.showTriggerCircle = root["showTriggerCircle"].asBool().unwrapOr(true);
        if (root.contains("triggerScale")) cfg.triggerScale = static_cast<float>(root["triggerScale"].asDouble().unwrapOr(1.0));
        if (root.contains("triggerOpacity")) cfg.triggerOpacity = static_cast<float>(root["triggerOpacity"].asDouble().unwrapOr(0.90));
    }

    // Export Eclipse .gdr2 (JSON / GDR2 container)
    bool exportGDR2(asp::fs::Path const& filePath) const {
        ensureParentDirectoryExists(filePath);
        matjson::Value root = matjson::Value::object();
        root["format"] = "GDR2";
        root["version"] = 2;
        root["bot"] = "MiniBot Studio";
        root["tps"] = cfg.targetTPS;
        root["duration"] = actions.empty() ? 0 : static_cast<int64_t>(actions.back().frame);

        matjson::Value inputsArr = matjson::Value::array();
        for (auto const& act : actions) {
            matjson::Value entry = matjson::Value::object();
            entry["frame"] = static_cast<int64_t>(act.frame);
            entry["btn"] = act.button;
            entry["down"] = act.down;
            entry["2p"] = act.player2;
            entry["x"] = act.xPos;
            entry["y"] = act.yPos;
            entry["yVel"] = act.yVel;
            entry["rot"] = static_cast<double>(act.rotation);
            inputsArr.push(entry);
        }
        root["inputs"] = inputsArr;

        std::ofstream out(pathToString(filePath), std::ios::binary);
        if (!out.is_open()) return false;
        out << root.dump(2);
        return true;
    }

    // Import Eclipse .gdr2 or .json macro
    bool importGDR2(asp::fs::Path const& filePath) {
        std::ifstream in(pathToString(filePath), std::ios::binary);
        if (!in.is_open()) return false;
        std::stringstream ss;
        ss << in.rdbuf();
        auto parsed = matjson::parse(ss.str());
        if (!parsed.isOk()) return false;

        auto& root = parsed.unwrap();
        if (!root.contains("inputs") || !root["inputs"].isArray()) return false;

        actions.clear();
        if (root.contains("tps")) {
            cfg.targetTPS = root["tps"].asInt().unwrapOr(240);
        }

        auto arrRes = root["inputs"].asArray();
        if (!arrRes.isOk()) return false;

        for (auto const& item : arrRes.unwrap()) {
            ReplayAction act;
            act.frame = static_cast<uint64_t>(item["frame"].asInt().unwrapOr(0));
            act.button = item["btn"].asInt().unwrapOr(1);
            act.down = item["down"].asBool().unwrapOr(true);
            act.player2 = item["2p"].asBool().unwrapOr(false);
            act.xPos = item["x"].asDouble().unwrapOr(0.0);
            act.yPos = item["y"].asDouble().unwrapOr(0.0);
            act.yVel = item["yVel"].asDouble().unwrapOr(0.0);
            act.rotation = static_cast<float>(item["rot"].asDouble().unwrapOr(0.0));
            actions.push_back(act);
        }

        std::sort(actions.begin(), actions.end(), [](ReplayAction const& a, ReplayAction const& b) {
            if (a.frame != b.frame) return a.frame < b.frame;
            return a.down && !b.down;
        });

        std::string stem = pathStemString(filePath);
        if (!stem.empty()) {
            cfg.activeMacroName = stem;
        }
        playbackCursor = 0;
        return true;
    }
};

static StudioState& getStudio() {
    static StudioState instance;
    return instance;
}

// ============================================================================
// Solid White Circle + Centered Black Square Trigger Overlay Node
// ============================================================================

class MiniBotTriggerButton : public CCMenuItemSpriteExtra {
public:
    static MiniBotTriggerButton* create(CCObject* target, SEL_MenuHandler callback) {
        auto container = CCSprite::create();
        container->setContentSize({36.f, 36.f});

        // Solid white circle via CCDrawNode
        auto draw = CCDrawNode::create();
        constexpr int SEGMENTS = 48;
        constexpr float RADIUS = 16.f;
        CCPoint circleVerts[SEGMENTS];
        for (int i = 0; i < SEGMENTS; ++i) {
            float angle = (2.f * 3.14159265f * static_cast<float>(i)) / static_cast<float>(SEGMENTS);
            circleVerts[i] = ccp(18.f + std::cos(angle) * RADIUS, 18.f + std::sin(angle) * RADIUS);
        }
        ccColor4F whiteFill = {1.f, 1.f, 1.f, 1.f};
        ccColor4F subtleRing = {0.85f, 0.85f, 0.85f, 1.f};
        draw->drawPolygon(circleVerts, SEGMENTS, whiteFill, 1.f, subtleRing);

        // Centered black square (stop/studio trigger emblem)
        CCPoint sqVerts[4] = {
            ccp(12.5f, 12.5f),
            ccp(23.5f, 12.5f),
            ccp(23.5f, 23.5f),
            ccp(12.5f, 23.5f)
        };
        ccColor4F blackFill = {0.06f, 0.06f, 0.07f, 1.f};
        draw->drawPolygon(sqVerts, 4, blackFill, 0.f, blackFill);

        container->addChild(draw);

        auto ret = new MiniBotTriggerButton();
        if (ret && ret->init(container, nullptr, target, callback)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

// ============================================================================
// 6-Category MiniBot Studio Popup (456x278 GJ_square01.png)
// ============================================================================

class MiniBotStudioPopup : public geode::Popup<> {
protected:
    int m_activeCategory = 0;
    CCNode* m_contentLayer = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    CCTextInputNode* m_speedInput = nullptr;
    std::vector<CCMenuItemSpriteExtra*> m_tabButtons;

    bool setup() override {
        this->setTitle("MiniBot Studio");
        auto winSize = m_mainLayer->getContentSize();

        // Status Header
        m_statusLabel = CCLabelBMFont::create("", "goldFont.fnt");
        m_statusLabel->setScale(0.42f);
        m_statusLabel->setPosition({winSize.width / 2.f, winSize.height - 36.f});
        m_mainLayer->addChild(m_statusLabel);
        refreshStatusLabel();

        // 6-Category Left Navigation Rail
        const char* categories[6] = {
            "Macro",
            "Speed & Step",
            "Practice",
            "Noclip",
            "Visuals",
            "HUD & IO"
        };

        auto tabMenu = CCMenu::create();
        tabMenu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(tabMenu);

        m_tabButtons.clear();
        for (int i = 0; i < 6; ++i) {
            auto spr = ButtonSprite::create(categories[i], 72, true, "bigFont.fnt", "GJ_button_04.png", 22.f, 0.45f);
            auto btn = CCMenuItemSpriteExtra::create(
                spr,
                this,
                menu_selector(MiniBotStudioPopup::onSelectCategory)
            );
            btn->setTag(i);
            btn->setPosition({54.f, winSize.height - 64.f - static_cast<float>(i) * 28.f});
            tabMenu->addChild(btn);
            m_tabButtons.push_back(btn);
        }

        // Right Content Panel Container
        m_contentLayer = CCNode::create();
        m_contentLayer->setPosition({104.f, 24.f});
        m_contentLayer->setContentSize({winSize.width - 118.f, winSize.height - 72.f});
        m_mainLayer->addChild(m_contentLayer);

        // Bottom Quick Action Bar (Save Config, Import .gdr2, Export .gdr2)
        auto bottomMenu = CCMenu::create();
        bottomMenu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(bottomMenu);

        auto importSpr = ButtonSprite::create("Import .gdr2", 68, true, "bigFont.fnt", "GJ_button_01.png", 20.f, 0.42f);
        auto importBtn = CCMenuItemSpriteExtra::create(importSpr, this, menu_selector(MiniBotStudioPopup::onImportGDR2));
        importBtn->setPosition({155.f, 18.f});
        bottomMenu->addChild(importBtn);

        auto exportSpr = ButtonSprite::create("Export .gdr2", 68, true, "bigFont.fnt", "GJ_button_01.png", 20.f, 0.42f);
        auto exportBtn = CCMenuItemSpriteExtra::create(exportSpr, this, menu_selector(MiniBotStudioPopup::onExportGDR2));
        exportBtn->setPosition({245.f, 18.f});
        bottomMenu->addChild(exportBtn);

        auto saveSpr = ButtonSprite::create("Save Config", 68, true, "bigFont.fnt", "GJ_button_02.png", 20.f, 0.42f);
        auto saveBtn = CCMenuItemSpriteExtra::create(saveSpr, this, menu_selector(MiniBotStudioPopup::onSaveConfig));
        saveBtn->setPosition({335.f, 18.f});
        bottomMenu->addChild(saveBtn);

        rebuildCategoryPage();
        return true;
    }

    void refreshStatusLabel() {
        auto& st = getStudio();
        const char* modeStr = st.cfg.mode == BotMode::Record ? "RECORDING"
            : (st.cfg.mode == BotMode::Playback ? "PLAYBACK" : "IDLE");
        auto text = fmt::format(
            "Mode: {} | Macro: {} ({} inputs) | TPS: {}",
            modeStr,
            st.cfg.activeMacroName,
            st.actions.size(),
            st.cfg.targetTPS
        );
        if (m_statusLabel) {
            m_statusLabel->setString(text.c_str());
        }
    }

    void addToggleRow(CCMenu* menu, const char* label, bool* targetBool, float x, float y) {
        auto toggle = CCMenuItemToggler::createWithStandardSprites(
            this,
            menu_selector(MiniBotStudioPopup::onGenericToggle),
            0.55f
        );
        toggle->toggle(*targetBool);
        toggle->setUserData(targetBool);
        toggle->setPosition({x, y});
        menu->addChild(toggle);

        auto lbl = CCLabelBMFont::create(label, "bigFont.fnt");
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setScale(0.34f);
        lbl->setPosition({x + 14.f, y});
        m_contentLayer->addChild(lbl);
    }

    void addSliderRow(CCMenu* menu, const char* label, float* targetVal, float minV, float maxV, float stepV, float x, float y) {
        auto text = fmt::format("{}: {:.2f}", label, *targetVal);
        auto lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        lbl->setAnchorPoint({0.f, 0.5f});
        lbl->setScale(0.32f);
        lbl->setPosition({x, y});
        m_contentLayer->addChild(lbl);

        auto minusSpr = ButtonSprite::create("-", 16, true, "bigFont.fnt", "GJ_button_04.png", 16.f, 0.45f);
        auto minusBtn = CCMenuItemSpriteExtra::create(minusSpr, this, menu_selector(MiniBotStudioPopup::onStepFloatDown));
        minusBtn->setPosition({x + 122.f, y});
        minusBtn->setUserData(targetVal);
        minusBtn->setTag(static_cast<int>(stepV * 1000.f));
        menu->addChild(minusBtn);

        auto plusSpr = ButtonSprite::create("+", 16, true, "bigFont.fnt", "GJ_button_04.png", 16.f, 0.45f);
        auto plusBtn = CCMenuItemSpriteExtra::create(plusSpr, this, menu_selector(MiniBotStudioPopup::onStepFloatUp));
        plusBtn->setPosition({x + 142.f, y});
        plusBtn->setUserData(targetVal);
        plusBtn->setTag(static_cast<int>(stepV * 1000.f));
        menu->addChild(plusBtn);
        (void)minV;
        (void)maxV;
    }

    void rebuildCategoryPage() {
        if (!m_contentLayer) return;
        m_contentLayer->removeAllChildrenWithCleanup(true);
        m_speedInput = nullptr;

        auto& st = getStudio();
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_contentLayer->addChild(menu);

        float topY = 178.f;
        float rowH = 22.f;

        if (m_activeCategory == 0) {
            // Category 1: Macro & Playback
            auto recSpr = ButtonSprite::create("Record", 54, true, "bigFont.fnt", "GJ_button_06.png", 20.f, 0.45f);
            auto recBtn = CCMenuItemSpriteExtra::create(recSpr, this, menu_selector(MiniBotStudioPopup::onModeRecord));
            recBtn->setPosition({36.f, topY});
            menu->addChild(recBtn);

            auto playSpr = ButtonSprite::create("Play", 54, true, "bigFont.fnt", "GJ_button_01.png", 20.f, 0.45f);
            auto playBtn = CCMenuItemSpriteExtra::create(playSpr, this, menu_selector(MiniBotStudioPopup::onModePlay));
            playBtn->setPosition({102.f, topY});
            menu->addChild(playBtn);

            auto stopSpr = ButtonSprite::create("Stop", 54, true, "bigFont.fnt", "GJ_button_04.png", 20.f, 0.45f);
            auto stopBtn = CCMenuItemSpriteExtra::create(stopSpr, this, menu_selector(MiniBotStudioPopup::onModeStop));
            stopBtn->setPosition({168.f, topY});
            menu->addChild(stopBtn);

            auto clearSpr = ButtonSprite::create("Clear", 54, true, "bigFont.fnt", "GJ_button_05.png", 20.f, 0.45f);
            auto clearBtn = CCMenuItemSpriteExtra::create(clearSpr, this, menu_selector(MiniBotStudioPopup::onClearMacro));
            clearBtn->setPosition({234.f, topY});
            menu->addChild(clearBtn);

            addToggleRow(menu, "Accuracy Correction", &st.cfg.accuracyCorrection, 14.f, topY - rowH * 1.3f);
            addToggleRow(menu, "Dual Player Sync", &st.cfg.dualPlayerSync, 174.f, topY - rowH * 1.3f);
            addToggleRow(menu, "Auto-Save Complete", &st.cfg.autoSaveOnComplete, 14.f, topY - rowH * 2.3f);
            addToggleRow(menu, "Ignore Live Inputs", &st.cfg.ignoreInputsOnPlayback, 174.f, topY - rowH * 2.3f);
            addToggleRow(menu, "Loop Playback", &st.cfg.loopPlayback, 14.f, topY - rowH * 3.3f);
        } else if (m_activeCategory == 1) {
            // Category 2: Typable Speedhack & 1-Tick Frame Stepper
            addToggleRow(menu, "Enable Speedhack", &st.cfg.speedhackEnabled, 14.f, topY);

            auto speedLbl = CCLabelBMFont::create("Speed:", "bigFont.fnt");
            speedLbl->setAnchorPoint({0.f, 0.5f});
            speedLbl->setScale(0.36f);
            speedLbl->setPosition({174.f, topY});
            m_contentLayer->addChild(speedLbl);

            m_speedInput = CCTextInputNode::create(68.f, 24.f, "1.00", "bigFont.fnt");
            m_speedInput->setAllowedChars("0123456789.");
            m_speedInput->setMaxLabelLength(6);
            m_speedInput->setLabelPlaceholderScale(0.45f);
            m_speedInput->setString(fmt::format("{:.2f}", st.cfg.speedhack));
            m_speedInput->setPosition({256.f, topY});
            m_contentLayer->addChild(m_speedInput);

            auto applySpr = ButtonSprite::create("Set", 36, true, "bigFont.fnt", "GJ_button_01.png", 18.f, 0.42f);
            auto applyBtn = CCMenuItemSpriteExtra::create(applySpr, this, menu_selector(MiniBotStudioPopup::onApplySpeedhack));
            applyBtn->setPosition({312.f, topY});
            menu->addChild(applyBtn);

            // Frame Stepper Controls
            addToggleRow(menu, "Frame Stepper Freeze", &st.cfg.frameStepperEnabled, 14.f, topY - rowH * 1.3f);

            auto stepSpr = ButtonSprite::create("Step +1 Tick", 88, true, "bigFont.fnt", "GJ_button_02.png", 20.f, 0.44f);
            auto stepBtn = CCMenuItemSpriteExtra::create(stepSpr, this, menu_selector(MiniBotStudioPopup::onStepOneTick));
            stepBtn->setPosition({235.f, topY - rowH * 1.3f});
            menu->addChild(stepBtn);

            addToggleRow(menu, "Audio Pitch Sync", &st.cfg.audioPitchSync, 14.f, topY - rowH * 2.4f);
            addToggleRow(menu, "Classic 240 TPS Lock", &st.cfg.classicPhysicsLock, 174.f, topY - rowH * 2.4f);
            addToggleRow(menu, "Delta Time Clamp", &st.cfg.deltaClamp, 14.f, topY - rowH * 3.4f);
        } else if (m_activeCategory == 2) {
            // Category 3: Practice & Checkpoints
            addToggleRow(menu, "Physics Checkpoint Fix", &st.cfg.checkpointFix, 14.f, topY);
            addToggleRow(menu, "Instant Respawn", &st.cfg.instantRespawn, 174.f, topY);
            addToggleRow(menu, "Auto-CP on Orb", &st.cfg.autoCheckpointOnOrb, 14.f, topY - rowH);
            addToggleRow(menu, "Auto-CP on Portal", &st.cfg.autoCheckpointOnPortal, 174.f, topY - rowH);
            addToggleRow(menu, "Interval Checkpoints", &st.cfg.autoIntervalCheckpoints, 14.f, topY - rowH * 2.f);
            addToggleRow(menu, "Keep CP on Exit", &st.cfg.keepCheckpointsOnExit, 174.f, topY - rowH * 2.f);
            addSliderRow(menu, "Respawn Delay", &st.cfg.respawnDelay, 0.0f, 1.0f, 0.05f, 14.f, topY - rowH * 3.1f);
        } else if (m_activeCategory == 3) {
            // Category 4: Noclip & Physics Assists
            addToggleRow(menu, "Noclip Enabled", &st.cfg.noclip, 14.f, topY);
            addToggleRow(menu, "Noclip P1 Only", &st.cfg.noclipP1Only, 174.f, topY);
            addToggleRow(menu, "Flash on Collision", &st.cfg.noclipFlashOnHit, 14.f, topY - rowH);
            addToggleRow(menu, "Safe Mode", &st.cfg.safeMode, 174.f, topY - rowH);
            addToggleRow(menu, "Anti-Cheat Bypass", &st.cfg.antiCheatBypass, 14.f, topY - rowH * 2.f);
            addToggleRow(menu, "Hitbox Multiplier", &st.cfg.hitboxMultiplierToggle, 174.f, topY - rowH * 2.f);
            addSliderRow(menu, "Hitbox Scale", &st.cfg.hitboxScale, 0.50f, 1.50f, 0.05f, 14.f, topY - rowH * 3.1f);
            addSliderRow(menu, "Flash Opacity", &st.cfg.noclipFlashOpacity, 0.05f, 0.80f, 0.05f, 174.f, topY - rowH * 3.1f);
        } else if (m_activeCategory == 4) {
            // Category 5: Visuals & Hitboxes
            addToggleRow(menu, "Show Hitboxes", &st.cfg.showHitboxes, 14.f, topY);
            addToggleRow(menu, "Hitboxes on Death", &st.cfg.showHitboxesOnDeath, 174.f, topY);
            addToggleRow(menu, "Show Player Trail", &st.cfg.showPlayerTrail, 14.f, topY - rowH);
            addToggleRow(menu, "Hide Attempt Text", &st.cfg.hideAttemptText, 174.f, topY - rowH);
            addToggleRow(menu, "Hide Practice UI", &st.cfg.hidePracticeButtons, 14.f, topY - rowH * 2.f);
            addToggleRow(menu, "Disable Object Pulse", &st.cfg.disablePulse, 174.f, topY - rowH * 2.f);
            addToggleRow(menu, "Disable Particles", &st.cfg.disableParticles, 14.f, topY - rowH * 3.f);
            addSliderRow(menu, "Hitbox Line", &st.cfg.hitboxLineWidth, 0.5f, 4.0f, 0.25f, 174.f, topY - rowH * 3.f);
        } else if (m_activeCategory == 5) {
            // Category 6: Live HUD & Trigger Circle
            addToggleRow(menu, "Live CPS HUD", &st.cfg.showCPSHud, 14.f, topY);
            addToggleRow(menu, "Noclip Accuracy HUD", &st.cfg.showNoclipHud, 174.f, topY);
            addToggleRow(menu, "Frame Counter HUD", &st.cfg.showFrameHud, 14.f, topY - rowH);
            addToggleRow(menu, "Speedhack HUD", &st.cfg.showSpeedHud, 174.f, topY - rowH);
            addToggleRow(menu, "White Circle Trigger", &st.cfg.showTriggerCircle, 14.f, topY - rowH * 2.f);
            addSliderRow(menu, "HUD Opacity", &st.cfg.hudOpacity, 0.20f, 1.0f, 0.05f, 14.f, topY - rowH * 3.1f);
            addSliderRow(menu, "Trigger Scale", &st.cfg.triggerScale, 0.60f, 1.50f, 0.10f, 174.f, topY - rowH * 3.1f);
        }
    }

    void onSelectCategory(CCObject* sender) {
        m_activeCategory = sender->getTag();
        rebuildCategoryPage();
    }

    void onGenericToggle(CCObject* sender) {
        auto toggler = static_cast<CCMenuItemToggler*>(sender);
        bool* ptr = static_cast<bool*>(toggler->getUserData());
        if (ptr) {
            *ptr = !toggler->isToggled();
        }
        refreshStatusLabel();
    }

    void onStepFloatDown(CCObject* sender) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        float* ptr = static_cast<float*>(btn->getUserData());
        float step = static_cast<float>(btn->getTag()) / 1000.f;
        if (ptr) {
            *ptr = std::max(0.05f, *ptr - step);
            rebuildCategoryPage();
        }
    }

    void onStepFloatUp(CCObject* sender) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        float* ptr = static_cast<float*>(btn->getUserData());
        float step = static_cast<float>(btn->getTag()) / 1000.f;
        if (ptr) {
            *ptr = std::min(5.0f, *ptr + step);
            rebuildCategoryPage();
        }
    }

    void onApplySpeedhack(CCObject*) {
        if (!m_speedInput) return;
        std::string raw = m_speedInput->getString();
        auto parsed = geode::utils::numFromString<float>(raw);
        if (parsed.isOk()) {
            float val = std::clamp(parsed.unwrap(), 0.05f, 20.0f);
            getStudio().cfg.speedhack = val;
            getStudio().cfg.speedhackEnabled = true;
            FLAlertLayer::create("MiniBot Speedhack", fmt::format("Speedhack set to {:.2f}x", val), "OK")->show();
            rebuildCategoryPage();
        }
    }

    void onStepOneTick(CCObject*) {
        auto& st = getStudio();
        st.cfg.frameStepperEnabled = true;
        st.cfg.stepRequested = true;
        this->onClose(nullptr);
    }

    void onModeRecord(CCObject*) {
        auto& st = getStudio();
        st.cfg.mode = BotMode::Record;
        st.actions.clear();
        st.checkpoints.clear();
        st.resetRuntimeCounters();
        refreshStatusLabel();
    }

    void onModePlay(CCObject*) {
        auto& st = getStudio();
        st.cfg.mode = BotMode::Playback;
        st.playbackCursor = 0;
        refreshStatusLabel();
    }

    void onModeStop(CCObject*) {
        auto& st = getStudio();
        st.cfg.mode = BotMode::Disabled;
        refreshStatusLabel();
    }

    void onClearMacro(CCObject*) {
        auto& st = getStudio();
        st.actions.clear();
        st.checkpoints.clear();
        st.resetRuntimeCounters();
        refreshStatusLabel();
    }

    void onSaveConfig(CCObject*) {
        getStudio().saveConfig();
        FLAlertLayer::create("MiniBot Studio", "Configuration saved.", "OK")->show();
    }

    void onImportGDR2(CCObject*) {
        geode::utils::file::FilePickOptions opts;
        opts.defaultPath = getStudio().getMacrosDir();
        geode::utils::file::FilePickOptions::Filter filter;
        filter.description = "Eclipse GDR2 / JSON Replays";
        filter.files = {"*.gdr2", "*.json"};
        opts.filters.push_back(filter);

        geode::async::spawn(
            geode::utils::file::pick(geode::utils::file::PickMode::OpenFile, opts),
            [](geode::Result<std::optional<asp::fs::Path>> res) {
                if (res.isOk()) {
                    auto optPath = res.unwrap();
                    if (optPath.has_value()) {
                        bool ok = getStudio().importGDR2(*optPath);
                        FLAlertLayer::create(
                            "Import Replay",
                            ok ? fmt::format("Loaded {} inputs from {}", getStudio().actions.size(), pathFilenameString(*optPath))
                               : "Failed to parse .gdr2 replay file.",
                            "OK"
                        )->show();
                    }
                }
            }
        );
    }

    void onExportGDR2(CCObject*) {
        auto& st = getStudio();
        auto dir = st.getMacrosDir();
        ensureDirectoryExists(dir);
        auto outPath = dir / fmt::format("{}.gdr2", st.cfg.activeMacroName);
        bool ok = st.exportGDR2(outPath);
        FLAlertLayer::create(
            "Export .gdr2",
            ok ? fmt::format("Exported {} inputs to {}", st.actions.size(), pathFilenameString(outPath))
               : "Failed to write .gdr2 replay file.",
            "OK"
        )->show();
    }

public:
    static MiniBotStudioPopup* create() {
        auto ret = new MiniBotStudioPopup();
        if (ret && ret->init(456.f, 278.f, "GJ_square01.png")) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

// ============================================================================
// CCScheduler Hook for Speedhack & 1-Tick Frame Stepper
// ============================================================================

class $modify(MiniBotSchedulerHook, CCScheduler) {
    void update(float dt) {
        auto& st = getStudio();
        if (st.cfg.deltaClamp && dt > 0.1f) {
            dt = 0.1f;
        }

        if (PlayLayer::get() != nullptr) {
            if (st.cfg.frameStepperEnabled) {
                if (st.cfg.stepRequested) {
                    st.cfg.stepRequested = false;
                    float fixedStep = 1.0f / static_cast<float>(std::max(60, st.cfg.targetTPS));
                    CCScheduler::update(fixedStep);
                }
                return;
            }

            if (st.cfg.speedhackEnabled && st.cfg.speedhack > 0.01f) {
                dt *= st.cfg.speedhack;
            }
        }

        CCScheduler::update(dt);
    }
};

// ============================================================================
// PlayLayer & GJBaseGameLayer Hooks (GD 2.2091 / Geode 6.1.0)
// ============================================================================

class $modify(MiniBotPlayLayerHook, PlayLayer) {
    struct Fields {
        CCLabelBMFont* m_hudLabel = nullptr;
        CCLayerColor* m_noclipFlash = nullptr;
        CCMenuItemSpriteExtra* m_triggerBtn = nullptr;
    };

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (!PlayLayer::init(level, dontCreateObjects)) {
            return false;
        }

        auto& st = getStudio();
        st.loadConfig();
        st.resetRuntimeCounters();

        auto winSize = CCDirector::sharedDirector()->getWinSize();

        // Noclip collision flash overlay
        m_fields->m_noclipFlash = CCLayerColor::create({255, 45, 45, 0});
        m_fields->m_noclipFlash->setContentSize(winSize);
        m_fields->m_noclipFlash->setZOrder(95);
        this->addChild(m_fields->m_noclipFlash);

        // Live CPS & Noclip Accuracy HUD
        m_fields->m_hudLabel = CCLabelBMFont::create("CPS: 0 | Acc: 100.00%", "chatFont.fnt");
        m_fields->m_hudLabel->setAnchorPoint({0.f, 1.f});
        m_fields->m_hudLabel->setPosition({10.f, winSize.height - 8.f});
        m_fields->m_hudLabel->setScale(0.65f * st.cfg.hudScale);
        m_fields->m_hudLabel->setOpacity(static_cast<GLubyte>(st.cfg.hudOpacity * 255.f));
        m_fields->m_hudLabel->setZOrder(100);
        this->addChild(m_fields->m_hudLabel);

        // Solid white circle with centered black square Studio Trigger
        auto triggerMenu = CCMenu::create();
        triggerMenu->setPosition({0.f, 0.f});
        triggerMenu->setZOrder(105);
        this->addChild(triggerMenu);

        m_fields->m_triggerBtn = MiniBotTriggerButton::create(
            this,
            menu_selector(MiniBotPlayLayerHook::onOpenMiniBotStudio)
        );
        if (m_fields->m_triggerBtn) {
            m_fields->m_triggerBtn->setScale(st.cfg.triggerScale);
            m_fields->m_triggerBtn->setOpacity(static_cast<GLubyte>(st.cfg.triggerOpacity * 255.f));
            m_fields->m_triggerBtn->setPosition({winSize.width - 28.f, winSize.height - 54.f});
            triggerMenu->addChild(m_fields->m_triggerBtn);
        }

        return true;
    }

    void onOpenMiniBotStudio(CCObject*) {
        if (auto popup = MiniBotStudioPopup::create()) {
            popup->show();
        }
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        auto& st = getStudio();
        st.elapsedSessionSeconds += static_cast<double>(dt);

        // Advance deterministic physics ticks
        double tickDt = 1.0 / static_cast<double>(std::max(60, st.cfg.targetTPS));
        st.physicsAccumulator += static_cast<double>(dt);

        while (st.physicsAccumulator >= tickDt) {
            st.physicsAccumulator -= tickDt;
            st.currentFrame++;
            st.totalPhysicsFrames++;

            if (st.currentlyColliding) {
                st.noclipCollisionFrames++;
            }

            // Execute scheduled playback actions via GJBaseGameLayer::handleButton
            if (st.cfg.mode == BotMode::Playback) {
                while (st.playbackCursor < st.actions.size() &&
                       st.actions[st.playbackCursor].frame <= st.currentFrame) {
                    auto const& act = st.actions[st.playbackCursor];
                    if (st.cfg.accuracyCorrection && m_player1 && !act.player2) {
                        m_player1->setPosition({
                            static_cast<float>(act.xPos),
                            static_cast<float>(act.yPos)
                        });
                    }
                    this->handleButton(act.down, act.button, !act.player2);
                    st.playbackCursor++;
                }

                if (st.cfg.loopPlayback && !st.actions.empty() && st.playbackCursor >= st.actions.size()) {
                    st.playbackCursor = 0;
                    st.currentFrame = 0;
                }
            }

            // Auto-interval checkpoints in Practice mode
            if (this->m_isPracticeMode && st.cfg.autoIntervalCheckpoints && st.cfg.checkpointIntervalFrames > 0) {
                if (st.currentFrame % static_cast<uint64_t>(st.cfg.checkpointIntervalFrames) == 0) {
                    this->markCheckpoint();
                }
            }
        }

        // Update Live CPS & Noclip Accuracy HUD
        if (m_fields->m_hudLabel) {
            bool anyHud = st.cfg.showCPSHud || st.cfg.showNoclipHud || st.cfg.showFrameHud || st.cfg.showSpeedHud;
            m_fields->m_hudLabel->setVisible(anyHud);
            if (anyHud) {
                std::string hudText;
                if (st.cfg.showCPSHud) {
                    hudText += fmt::format("CPS: {}", st.computeLiveCPS());
                }
                if (st.cfg.showNoclipHud) {
                    if (!hudText.empty()) hudText += " | ";
                    hudText += fmt::format("Acc: {:.2f}%", st.computeNoclipAccuracy());
                }
                if (st.cfg.showFrameHud) {
                    if (!hudText.empty()) hudText += " | ";
                    hudText += fmt::format("F: {}", st.currentFrame);
                }
                if (st.cfg.showSpeedHud && st.cfg.speedhackEnabled) {
                    if (!hudText.empty()) hudText += " | ";
                    hudText += fmt::format("{:.2f}x", st.cfg.speedhack);
                }
                m_fields->m_hudLabel->setString(hudText.c_str());
                m_fields->m_hudLabel->setScale(0.65f * st.cfg.hudScale);
                m_fields->m_hudLabel->setOpacity(static_cast<GLubyte>(st.cfg.hudOpacity * 255.f));
            }
        }

        if (m_fields->m_triggerBtn) {
            m_fields->m_triggerBtn->setVisible(st.cfg.showTriggerCircle);
            m_fields->m_triggerBtn->setScale(st.cfg.triggerScale);
            m_fields->m_triggerBtn->setOpacity(static_cast<GLubyte>(st.cfg.triggerOpacity * 255.f));
        }

        if (m_fields->m_noclipFlash) {
            GLubyte targetAlpha = (st.cfg.noclip && st.cfg.noclipFlashOnHit && st.currentlyColliding)
                ? static_cast<GLubyte>(st.cfg.noclipFlashOpacity * 255.f)
                : 0;
            m_fields->m_noclipFlash->setOpacity(targetAlpha);
        }
        st.currentlyColliding = false;
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        auto& st = getStudio();
        if (st.cfg.noclip) {
            if (!st.cfg.noclipP1Only || player == m_player1) {
                st.currentlyColliding = true;
                return;
            }
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        auto& st = getStudio();
        if (!this->m_isPracticeMode || st.checkpoints.empty()) {
            st.resetRuntimeCounters();
        } else if (st.cfg.checkpointFix) {
            auto const& cp = st.checkpoints.back();
            st.currentFrame = cp.frame;
            st.playbackCursor = cp.actionCursor;
            if (m_player1) {
                m_player1->setPosition({static_cast<float>(cp.p1X), static_cast<float>(cp.p1Y)});
                m_player1->m_yVelocity = cp.p1YVel;
                m_player1->setRotation(cp.p1Rot);
            }
            if (m_player2 && st.cfg.dualPlayerSync) {
                m_player2->setPosition({static_cast<float>(cp.p2X), static_cast<float>(cp.p2Y)});
                m_player2->m_yVelocity = cp.p2YVel;
                m_player2->setRotation(cp.p2Rot);
            }
        }
    }

    void levelComplete() {
        auto& st = getStudio();
        if (st.cfg.safeMode && (st.cfg.noclip || (st.cfg.speedhackEnabled && st.cfg.speedhack < 1.0f))) {
            this->resetLevel();
            return;
        }
        if (st.cfg.mode == BotMode::Record && st.cfg.autoSaveOnComplete) {
            auto dir = st.getMacrosDir();
            ensureDirectoryExists(dir);
            st.exportGDR2(dir / fmt::format("{}_complete.gdr2", st.cfg.activeMacroName));
        }
        PlayLayer::levelComplete();
    }
};

// ============================================================================
// GJBaseGameLayer Hook for Recording Inputs & Practice Checkpoints
// ============================================================================

class $modify(MiniBotBaseGameHook, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto& st = getStudio();

        if (down) {
            st.recordClickTimestamp();
        }

        if (st.cfg.mode == BotMode::Record) {
            ReplayAction act;
            act.frame = st.currentFrame;
            act.button = button;
            act.down = down;
            act.player2 = !isPlayer1;
            PlayerObject* targetPlayer = isPlayer1 ? m_player1 : m_player2;
            if (targetPlayer) {
                act.xPos = targetPlayer->getPositionX();
                act.yPos = targetPlayer->getPositionY();
                act.yVel = targetPlayer->m_yVelocity;
                act.rotation = targetPlayer->getRotation();
            }
            st.actions.push_back(act);
        }

        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    CheckpointObject* markCheckpoint() {
        auto cpObj = GJBaseGameLayer::markCheckpoint();
        auto& st = getStudio();
        if (st.cfg.checkpointFix) {
            FrameCheckpoint cp;
            cp.frame = st.currentFrame;
            cp.actionCursor = st.playbackCursor;
            if (m_player1) {
                cp.p1X = m_player1->getPositionX();
                cp.p1Y = m_player1->getPositionY();
                cp.p1YVel = m_player1->m_yVelocity;
                cp.p1Rot = m_player1->getRotation();
                cp.p1UpsideDown = m_player1->m_isUpsideDown;
            }
            if (m_player2) {
                cp.p2X = m_player2->getPositionX();
                cp.p2Y = m_player2->getPositionY();
                cp.p2YVel = m_player2->m_yVelocity;
                cp.p2Rot = m_player2->getRotation();
                cp.p2UpsideDown = m_player2->m_isUpsideDown;
            }
            st.checkpoints.push_back(cp);
        }
        return cpObj;
    }
};
