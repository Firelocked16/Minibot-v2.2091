#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/GameManager.hpp>
#include <vector>
#include <deque>
#include <fstream>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <chrono>
#include <algorithm>

using namespace geode::prelude;

struct MacroAction {
    int tick;
    int btn;
    bool down;
    bool p1;
};

struct CheckpointEntry {
    int tick;
    size_t count;
};

enum class BotState {
    Off,
    Record,
    Playback
};

static BotState g_botState = BotState::Off;
static int g_tick = 0;
static size_t g_playIdx = 0;
static double g_speed = 1.0;
static std::string g_speedStr = "1.0";

static bool g_practiceFix = true;
static bool g_ignoreInput = true;
static bool g_noclip = false;
static bool g_noSpikes = false;
static bool g_jumpHack = false;
static bool g_freezePlayer = false;
static bool g_safeMode = false;
static bool g_noPulse = false;
static bool g_noGlow = false;
static bool g_hideAttempts = false;
static bool g_layoutMode = false;
static bool g_unlockAll = false;
static bool g_showHud = true;

static bool g_stepMode = false;
static bool g_stepOnce = false;
static bool g_menuOpen = false;
static CCPoint g_fabPos = {36.f, 160.f};

static std::vector<MacroAction> g_actions;
static std::vector<CheckpointEntry> g_checkpoints;
static std::deque<double> g_clickTimes;
static int g_totalFrames = 0;
static int g_deathFrames = 0;
static bool g_diedThisTick = false;

static double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

static std::filesystem::path macroFilePath() {
    auto dir = Mod::get()->getConfigDir();
    std::filesystem::create_directories(dir);
    return dir / "macro.mbot";
}

static void writeMacro() {
    std::ofstream out(macroFilePath());
    if (!out.is_open()) return;
    out << g_actions.size() << "\n";
    for (auto const& a : g_actions) {
        out << a.tick << " " << a.btn << " " << (a.down ? 1 : 0) << " " << (a.p1 ? 1 : 0) << "\n";
    }
}

static bool readMacro() {
    std::ifstream in(macroFilePath());
    if (!in.is_open()) return false;
    size_t n = 0;
    if (!(in >> n)) return false;
    g_actions.clear();
    g_actions.reserve(n);
    for (size_t i = 0; i < n; i++) {
        int t, b, d, p;
        if (in >> t >> b >> d >> p) {
            g_actions.push_back({t, b, d != 0, p != 0});
        }
    }
    return true;
}

static CCNode* makeCircleSquareIcon(float radius = 16.f) {
    auto root = CCNode::create();
    root->setContentSize({radius * 2.f, radius * 2.f});
    root->setAnchorPoint({0.5f, 0.5f});

    auto circle = CCDrawNode::create();
    std::vector<CCPoint> outerPts;
    std::vector<CCPoint> innerPts;
    const int segs = 40;
    const float border = 2.2f;
    for (int i = 0; i < segs; i++) {
        float ang = (2.f * 3.14159265f * i) / segs;
        outerPts.push_back({radius + std::cos(ang) * radius, radius + std::sin(ang) * radius});
        innerPts.push_back({radius + std::cos(ang) * (radius - border), radius + std::sin(ang) * (radius - border)});
    }
    circle->drawPolygon(outerPts.data(), segs, {0.06f, 0.06f, 0.06f, 1.f}, 0.f, {0.f, 0.f, 0.f, 0.f});
    circle->drawPolygon(innerPts.data(), segs, {0.97f, 0.97f, 0.97f, 1.f}, 0.f, {0.f, 0.f, 0.f, 0.f});
    root->addChild(circle);

    float halfSq = radius * 0.44f;
    CCPoint sqPts[4] = {
        {radius - halfSq, radius - halfSq},
        {radius + halfSq, radius - halfSq},
        {radius + halfSq, radius + halfSq},
        {radius - halfSq, radius + halfSq}
    };
    auto sq = CCDrawNode::create();
    sq->drawPolygon(sqPts, 4, {0.06f, 0.06f, 0.06f, 1.f}, 0.f, {0.f, 0.f, 0.f, 0.f});
    root->addChild(sq);

    return root;
}

class ModOverlay : public CCLayerColor {
protected:
    int m_tab = 0;
    CCNode* m_panel = nullptr;
    CCNode* m_body = nullptr;
    CCLabelBMFont* m_footer = nullptr;
    TextInput* m_speedInput = nullptr;

    bool init() override {
        if (!CCLayerColor::initWithColor({0, 0, 0, 145})) return false;
        this->setTouchEnabled(true);
        this->setKeypadEnabled(true);

        auto win = CCDirector::sharedDirector()->getWinSize();
        float pw = 430.f;
        float ph = 268.f;

        m_panel = CCNode::create();
        m_panel->setContentSize({pw, ph});
        m_panel->setPosition({(win.width - pw) * 0.5f, (win.height - ph) * 0.5f});
        this->addChild(m_panel);

        auto bg = CCDrawNode::create();
        CCPoint box[4] = {{0.f, 0.f}, {pw, 0.f}, {pw, ph}, {0.f, ph}};
        bg->drawPolygon(box, 4, {0.97f, 0.97f, 0.97f, 1.f}, 2.f, {0.08f, 0.08f, 0.08f, 1.f});
        m_panel->addChild(bg);

        auto headerBg = CCDrawNode::create();
        CCPoint hbox[4] = {{0.f, ph - 32.f}, {pw, ph - 32.f}, {pw, ph}, {0.f, ph}};
        headerBg->drawPolygon(hbox, 4, {0.08f, 0.08f, 0.08f, 1.f}, 0.f, {0.f, 0.f, 0.f, 0.f});
        m_panel->addChild(headerBg);

        auto badge = makeCircleSquareIcon(10.f);
        badge->setPosition({18.f, ph - 16.f});
        m_panel->addChild(badge);

        auto title = CCLabelBMFont::create("MINIBOT // CONTROL", "bigFont.fnt");
        title->setScale(0.42f);
        title->setColor({248, 248, 248});
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({34.f, ph - 16.f});
        m_panel->addChild(title);

        auto topMenu = CCMenu::create();
        topMenu->setPosition({0.f, 0.f});
        m_panel->addChild(topMenu);

        auto closeLbl = CCLabelBMFont::create("X", "bigFont.fnt");
        closeLbl->setScale(0.48f);
        closeLbl->setColor({248, 248, 248});
        auto closeBtn = CCMenuItemSpriteExtra::create(closeLbl, this, menu_selector(ModOverlay::onCloseBtn));
        closeBtn->setPosition({pw - 18.f, ph - 16.f});
        topMenu->addChild(closeBtn);

        const char* tabNames[4] = {"Bot", "Speed / Step", "Player", "Visual / Util"};
        for (int i = 0; i < 4; i++) {
            float tx = 58.f + i * 104.f;
            float ty = ph - 47.f;

            auto pill = CCDrawNode::create();
            CCPoint ppts[4] = {{tx - 46.f, ty - 10.f}, {tx + 46.f, ty - 10.f}, {tx + 46.f, ty + 10.f}, {tx - 46.f, ty + 10.f}};
            bool active = (m_tab == i);
            pill->drawPolygon(
                ppts, 4,
                active ? ccColor4F{0.08f, 0.08f, 0.08f, 1.f} : ccColor4F{0.90f, 0.90f, 0.90f, 1.f},
                1.f,
                {0.08f, 0.08f, 0.08f, 1.f}
            );
            m_panel->addChild(pill);

            auto tlbl = CCLabelBMFont::create(tabNames[i], "bigFont.fnt");
            tlbl->setScale(0.32f);
            tlbl->setColor(active ? ccColor3B{248, 248, 248} : ccColor3B{20, 20, 20});
            auto tbtn = CCMenuItemSpriteExtra::create(tlbl, this, menu_selector(ModOverlay::onTab));
            tbtn->setTag(i);
            tbtn->setPosition({tx, ty});
            topMenu->addChild(tbtn);
        }

        m_footer = CCLabelBMFont::create("", "chatFont.fnt");
        m_footer->setScale(0.62f);
        m_footer->setColor({35, 35, 35});
        m_footer->setPosition({pw * 0.5f, 14.f});
        m_panel->addChild(m_footer);

        rebuildBody();
        refreshFooter();
        return true;
    }

    void refreshFooter() {
        if (!m_footer) return;
        const char* st = (g_botState == BotState::Record) ? "REC" : (g_botState == BotState::Playback ? "PLAY" : "OFF");
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Mode: %s  |  Tick: %d  |  Actions: %zu  |  Speed: %sx",
            st, g_tick, g_actions.size(), g_speedStr.c_str());
        m_footer->setString(buf);
    }

    void addRowToggle(CCMenu* menu, float x, float y, const char* label, bool val, SEL_MenuHandler cb, int tag = 0) {
        auto box = CCDrawNode::create();
        CCPoint r[4] = {{x - 92.f, y - 13.f}, {x + 92.f, y - 13.f}, {x + 92.f, y + 13.f}, {x - 92.f, y + 13.f}};
        box->drawPolygon(r, 4, {0.93f, 0.93f, 0.93f, 1.f}, 1.f, {0.15f, 0.15f, 0.15f, 1.f});
        m_body->addChild(box);

        auto txt = CCLabelBMFont::create(label, "bigFont.fnt");
        txt->setScale(0.32f);
        txt->setColor({20, 20, 20});
        txt->setAnchorPoint({0.f, 0.5f});
        txt->setPosition({x - 84.f, y});
        m_body->addChild(txt);

        auto ind = CCDrawNode::create();
        CCPoint ir[4] = {{x + 62.f, y - 7.f}, {x + 84.f, y - 7.f}, {x + 84.f, y + 7.f}, {x + 62.f, y + 7.f}};
        ind->drawPolygon(
            ir, 4,
            val ? ccColor4F{0.08f, 0.08f, 0.08f, 1.f} : ccColor4F{0.98f, 0.98f, 0.98f, 1.f},
            1.2f,
            {0.08f, 0.08f, 0.08f, 1.f}
        );
        m_body->addChild(ind);

        auto hit = CCSprite::create();
        hit->setTextureRect({0, 0, 184, 26});
        hit->setOpacity(0);
        auto btn = CCMenuItemSpriteExtra::create(hit, this, cb);
        btn->setTag(tag);
        btn->setPosition({x, y});
        menu->addChild(btn);
    }

    void addActionBtn(CCMenu* menu, float x, float y, const char* label, bool inverted, SEL_MenuHandler cb, int tag = 0) {
        auto box = CCDrawNode::create();
        CCPoint r[4] = {{x - 92.f, y - 13.f}, {x + 92.f, y - 13.f}, {x + 92.f, y + 13.f}, {x - 92.f, y + 13.f}};
        box->drawPolygon(
            r, 4,
            inverted ? ccColor4F{0.08f, 0.08f, 0.08f, 1.f} : ccColor4F{0.93f, 0.93f, 0.93f, 1.f},
            1.f,
            {0.08f, 0.08f, 0.08f, 1.f}
        );
        m_body->addChild(box);

        auto txt = CCLabelBMFont::create(label, "bigFont.fnt");
        txt->setScale(0.33f);
        txt->setColor(inverted ? ccColor3B{248, 248, 248} : ccColor3B{20, 20, 20});
        auto btn = CCMenuItemSpriteExtra::create(txt, this, cb);
        btn->setTag(tag);
        btn->setPosition({x, y});
        menu->addChild(btn);
    }

    void rebuildBody() {
        if (m_body) {
            m_body->removeFromParent();
            m_body = nullptr;
        }
        m_speedInput = nullptr;

        float pw = 430.f;
        m_body = CCNode::create();
        m_body->setContentSize({pw, 185.f});
        m_body->setPosition({0.f, 24.f});
        m_panel->addChild(m_body);

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_body->addChild(menu);

        float colL = 114.f;
        float colR = 316.f;

        if (m_tab == 0) {
            addActionBtn(menu, colL, 160.f, "Mode: OFF", g_botState == BotState::Off, menu_selector(ModOverlay::onSetMode), 0);
            addActionBtn(menu, colR, 160.f, "Mode: RECORD", g_botState == BotState::Record, menu_selector(ModOverlay::onSetMode), 1);
            addActionBtn(menu, colL, 126.f, "Mode: PLAYBACK", g_botState == BotState::Playback, menu_selector(ModOverlay::onSetMode), 2);
            addActionBtn(menu, colR, 126.f, "Clear Macro", false, menu_selector(ModOverlay::onClearMacro));
            addActionBtn(menu, colL, 92.f, "Save (.mbot)", false, menu_selector(ModOverlay::onSaveMacro));
            addActionBtn(menu, colR, 92.f, "Load (.mbot)", false, menu_selector(ModOverlay::onLoadMacro));
            addRowToggle(menu, colL, 58.f, "Practice Fix", g_practiceFix, menu_selector(ModOverlay::onToggleFlag), 1);
            addRowToggle(menu, colR, 58.f, "Ignore Input", g_ignoreInput, menu_selector(ModOverlay::onToggleFlag), 2);
        } else if (m_tab == 1) {
            auto lbl = CCLabelBMFont::create("Custom Speed Multiplier:", "bigFont.fnt");
            lbl->setScale(0.34f);
            lbl->setColor({20, 20, 20});
            lbl->setAnchorPoint({0.f, 0.5f});
            lbl->setPosition({24.f, 160.f});
            m_body->addChild(lbl);

            m_speedInput = TextInput::create(220.f, "1.0", "chatFont.fnt");
            m_speedInput->setFilter("0123456789.eE+-");
            m_speedInput->setMaxCharCount(36);
            m_speedInput->setString(g_speedStr);
            m_speedInput->setPosition({134.f, 128.f});
            m_body->addChild(m_speedInput);

            addActionBtn(menu, colR, 128.f, "Apply Speed", true, menu_selector(ModOverlay::onApplySpeed));
            addActionBtn(menu, colL, 90.f, "Reset to 1.0x", false, menu_selector(ModOverlay::onResetSpeed));
            addRowToggle(menu, colR, 90.f, "Frame Step Lock", g_stepMode, menu_selector(ModOverlay::onToggleFlag), 12);
            addActionBtn(menu, colL, 52.f, "Step +1 Tick", true, menu_selector(ModOverlay::onStepTick));
            addRowToggle(menu, colR, 52.f, "HUD (CPS / Acc)", g_showHud, menu_selector(ModOverlay::onToggleFlag), 13);
        } else if (m_tab == 2) {
            addRowToggle(menu, colL, 160.f, "Noclip", g_noclip, menu_selector(ModOverlay::onToggleFlag), 3);
            addRowToggle(menu, colR, 160.f, "No Spikes", g_noSpikes, menu_selector(ModOverlay::onToggleFlag), 4);
            addRowToggle(menu, colL, 126.f, "Jump Hack", g_jumpHack, menu_selector(ModOverlay::onToggleFlag), 5);
            addRowToggle(menu, colR, 126.f, "Freeze Player", g_freezePlayer, menu_selector(ModOverlay::onToggleFlag), 6);
            addRowToggle(menu, colL, 92.f, "Safe Mode", g_safeMode, menu_selector(ModOverlay::onToggleFlag), 7);
            addActionBtn(menu, colR, 92.f, "Instant Complete", true, menu_selector(ModOverlay::onInstantComplete));
            addActionBtn(menu, colL, 58.f, "Reset Level", false, menu_selector(ModOverlay::onResetLevel));
            addActionBtn(menu, colR, 58.f, "Reset Noclip Acc", false, menu_selector(ModOverlay::onResetAcc));
        } else {
            addRowToggle(menu, colL, 160.f, "Layout Mode", g_layoutMode, menu_selector(ModOverlay::onToggleFlag), 8);
            addRowToggle(menu, colR, 160.f, "No Pulse", g_noPulse, menu_selector(ModOverlay::onToggleFlag), 9);
            addRowToggle(menu, colL, 126.f, "No Glow", g_noGlow, menu_selector(ModOverlay::onToggleFlag), 10);
            addRowToggle(menu, colR, 126.f, "Hide Attempts", g_hideAttempts, menu_selector(ModOverlay::onToggleFlag), 11);
            addRowToggle(menu, colL, 92.f, "Unlock All Icons", g_unlockAll, menu_selector(ModOverlay::onToggleFlag), 14);
            addRowToggle(menu, colR, 92.f, "HUD (CPS / Acc)", g_showHud, menu_selector(ModOverlay::onToggleFlag), 13);
        }
    }

    void onTab(CCObject* sender) {
        m_tab = sender->getTag();
        rebuildBody();
    }

    void onSetMode(CCObject* sender) {
        int tag = sender->getTag();
        if (tag == 0) g_botState = BotState::Off;
        else if (tag == 1) g_botState = BotState::Record;
        else if (tag == 2) {
            g_botState = BotState::Playback;
            g_playIdx = 0;
        }
        rebuildBody();
        refreshFooter();
    }

    void onClearMacro(CCObject*) {
        g_actions.clear();
        g_checkpoints.clear();
        g_tick = 0;
        g_playIdx = 0;
        refreshFooter();
    }

    void onSaveMacro(CCObject*) {
        writeMacro();
        FLAlertLayer::create("MiniBot", "Saved macro to disk.", "OK")->show();
    }

    void onLoadMacro(CCObject*) {
        if (readMacro()) {
            g_playIdx = 0;
            refreshFooter();
            FLAlertLayer::create("MiniBot", "Loaded macro from disk.", "OK")->show();
        } else {
            FLAlertLayer::create("MiniBot", "No saved macro found.", "OK")->show();
        }
    }

    void onApplySpeed(CCObject*) {
        if (!m_speedInput) return;
        std::string raw = m_speedInput->getString();
        if (raw.empty()) return;
        char* endPtr = nullptr;
        double parsed = std::strtod(raw.c_str(), &endPtr);
        if (endPtr == raw.c_str() || !std::isfinite(parsed)) return;
        if (parsed < 1e-19) parsed = 1e-19;
        if (parsed > 700000000.0) parsed = 700000000.0;
        g_speed = parsed;
        g_speedStr = raw;
        refreshFooter();
    }

    void onResetSpeed(CCObject*) {
        g_speed = 1.0;
        g_speedStr = "1.0";
        if (m_speedInput) m_speedInput->setString("1.0");
        refreshFooter();
    }

    void onStepTick(CCObject*) {
        g_stepMode = true;
        g_stepOnce = true;
        if (auto pl = PlayLayer::get()) {
            pl->resume();
        }
        closeOverlay();
    }

    void onToggleFlag(CCObject* sender) {
        switch (sender->getTag()) {
            case 1: g_practiceFix = !g_practiceFix; break;
            case 2: g_ignoreInput = !g_ignoreInput; break;
            case 3: g_noclip = !g_noclip; break;
            case 4: g_noSpikes = !g_noSpikes; break;
            case 5: g_jumpHack = !g_jumpHack; break;
            case 6: g_freezePlayer = !g_freezePlayer; break;
            case 7: g_safeMode = !g_safeMode; break;
            case 8: g_layoutMode = !g_layoutMode; break;
            case 9: g_noPulse = !g_noPulse; break;
            case 10: g_noGlow = !g_noGlow; break;
            case 11: g_hideAttempts = !g_hideAttempts; break;
            case 12: g_stepMode = !g_stepMode; break;
            case 13: g_showHud = !g_showHud; break;
            case 14: g_unlockAll = !g_unlockAll; break;
            default: break;
        }
        rebuildBody();
    }

    void onInstantComplete(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            closeOverlay();
            pl->playEndAnimationToPos({0.f, 0.f});
        }
    }

    void onResetLevel(CCObject*) {
        if (auto pl = PlayLayer::get()) {
            closeOverlay();
            pl->resetLevel();
        }
    }

    void onResetAcc(CCObject*) {
        g_totalFrames = 0;
        g_deathFrames = 0;
    }

    void onCloseBtn(CCObject*) {
        closeOverlay();
    }

    void keyBackClicked() override {
        closeOverlay();
    }

public:
    void closeOverlay() {
        g_menuOpen = false;
        this->removeFromParent();
    }

    static ModOverlay* create() {
        auto ret = new ModOverlay();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

static void toggleModOverlay() {
    auto scene = CCDirector::sharedDirector()->getRunningScene();
    if (!scene) return;
    if (auto existing = typeinfo_cast<ModOverlay*>(scene->getChildByID("minibot-overlay"))) {
        existing->closeOverlay();
        return;
    }
    auto overlay = ModOverlay::create();
    if (overlay) {
        overlay->setID("minibot-overlay");
        overlay->setZOrder(9999);
        scene->addChild(overlay);
        g_menuOpen = true;
    }
}

class FloatingButton : public CCLayer {
protected:
    CCNode* m_icon = nullptr;
    bool m_dragging = false;
    CCPoint m_startTouch = {0.f, 0.f};
    CCPoint m_startPos = {0.f, 0.f};

    bool init() override {
        if (!CCLayer::init()) return false;
        this->setTouchEnabled(true);
        this->setTouchMode(kCCTouchesOneByOne);
        this->setTouchPriority(-500);

        m_icon = makeCircleSquareIcon(16.f);
        m_icon->setPosition(g_fabPos);
        this->addChild(m_icon);
        return true;
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!m_icon) return false;
        auto pt = touch->getLocation();
        if (ccpDistance(pt, m_icon->getPosition()) <= 20.f) {
            m_dragging = false;
            m_startTouch = pt;
            m_startPos = m_icon->getPosition();
            return true;
        }
        return false;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_icon) return;
        auto pt = touch->getLocation();
        if (ccpDistance(pt, m_startTouch) > 6.f) {
            m_dragging = true;
        }
        if (m_dragging) {
            auto win = CCDirector::sharedDirector()->getWinSize();
            float nx = std::clamp(m_startPos.x + (pt.x - m_startTouch.x), 18.f, win.width - 18.f);
            float ny = std::clamp(m_startPos.y + (pt.y - m_startTouch.y), 18.f, win.height - 18.f);
            g_fabPos = {nx, ny};
            m_icon->setPosition(g_fabPos);
        }
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (!m_dragging) {
            toggleModOverlay();
        }
    }

public:
    static FloatingButton* create() {
        auto ret = new FloatingButton();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

static void ensureFloatingButton(CCScene* scene) {
    if (!scene) return;
    if (!scene->getChildByID("minibot-fab")) {
        auto fab = FloatingButton::create();
        fab->setID("minibot-fab");
        fab->setZOrder(9998);
        scene->addChild(fab);
    }
}

class $modify(BotKeyboard, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat) {
        if (down && !repeat && key == enumKeyCodes::KEY_Tab) {
            toggleModOverlay();
            return true;
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat);
    }
};

class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        if (g_stepMode) {
            if (g_stepOnce) {
                g_stepOnce = false;
                CCScheduler::update(1.0f / 240.0f);
            }
            return;
        }
        double scaled = static_cast<double>(dt) * g_speed;
        CCScheduler::update(static_cast<float>(scaled));
    }
};

class $modify(BotGameLayer, GJBaseGameLayer) {
    void processCommands(float dt) {
        g_diedThisTick = false;

        if (g_botState == BotState::Playback) {
            while (g_playIdx < g_actions.size() && g_actions[g_playIdx].tick <= g_tick) {
                auto const& act = g_actions[g_playIdx];
                GJBaseGameLayer::handleButton(act.down, act.btn, act.p1);
                g_playIdx++;
            }
        }

        if (g_freezePlayer && m_player1) {
            m_player1->m_yVelocity = 0.0;
        }

        GJBaseGameLayer::processCommands(dt);

        if (g_botState != BotState::Off) {
            g_tick++;
        }

        g_totalFrames++;
        if (g_diedThisTick) {
            g_deathFrames++;
        }
    }

    void handleButton(bool push, int button, bool player1) {
        if (g_botState == BotState::Playback && g_ignoreInput) {
            return;
        }

        if (push) {
            double t = nowSeconds();
            g_clickTimes.push_back(t);
            while (!g_clickTimes.empty() && (t - g_clickTimes.front()) > 1.0) {
                g_clickTimes.pop_front();
            }
        }

        if (g_jumpHack && push && m_player1) {
            m_player1->m_isOnGround = true;
        }

        if (g_botState == BotState::Record) {
            g_actions.push_back({g_tick, button, push, player1});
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

    void updateColor(ccColor3B& color, float fadeTime, int colorID, bool blending, float opacity, ccHSVValue& copyHSV, int colorIDToCopy, bool copyOpacity, EffectGameObject* callerObject, int unk1, int unk2) {
        if (g_noPulse && colorID == 1007) return;
        GJBaseGameLayer::updateColor(color, fadeTime, colorID, blending, opacity, copyHSV, colorIDToCopy, copyOpacity, callerObject, unk1, unk2);
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields {
        CCLabelBMFont* hudLabel = nullptr;
    };

    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;

        g_totalFrames = 0;
        g_deathFrames = 0;
        g_clickTimes.clear();

        auto win = CCDirector::sharedDirector()->getWinSize();
        m_fields->hudLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_fields->hudLabel->setScale(0.65f);
        m_fields->hudLabel->setAnchorPoint({0.f, 1.f});
        m_fields->hudLabel->setPosition({8.f, win.height - 8.f});
        m_fields->hudLabel->setZOrder(500);
        this->addChild(m_fields->hudLabel);

        return true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (m_attemptLabel) {
            m_attemptLabel->setVisible(!g_hideAttempts);
        }

        if (m_fields->hudLabel) {
            m_fields->hudLabel->setVisible(g_showHud);
            if (g_showHud) {
                double t = nowSeconds();
                while (!g_clickTimes.empty() && (t - g_clickTimes.front()) > 1.0) {
                    g_clickTimes.pop_front();
                }
                int cps = static_cast<int>(g_clickTimes.size());
                double acc = 100.0;
                if (g_totalFrames > 0) {
                    acc = 100.0 * (1.0 - (static_cast<double>(g_deathFrames) / static_cast<double>(g_totalFrames)));
                    if (acc < 0.0) acc = 0.0;
                }
                char buf[96];
                std::snprintf(buf, sizeof(buf), "CPS: %d  |  Acc: %.2f%%", cps, acc);
                m_fields->hudLabel->setString(buf);
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        g_diedThisTick = true;
        if (g_noclip) return;
        PlayLayer::destroyPlayer(player, obj);
    }

    void levelComplete() {
        if (g_safeMode) {
            this->resetLevel();
            return;
        }
        PlayLayer::levelComplete();
    }

    void addObject(GameObject* obj) {
        if (obj) {
            if (g_noGlow) {
                obj->m_hasNoGlow = true;
            }
            if (g_layoutMode && obj->m_objectType == GameObjectType::Decoration) {
                obj->setVisible(false);
            }
        }
        PlayLayer::addObject(obj);
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_stepMode = false;
        g_totalFrames = 0;
        g_deathFrames = 0;

        if (m_isPracticeMode && g_practiceFix && !g_checkpoints.empty()) {
            auto const& cp = g_checkpoints.back();
            g_tick = cp.tick;
            if (g_botState == BotState::Record) {
                if (g_actions.size() > cp.count) {
                    g_actions.resize(cp.count);
                }
                g_actions.push_back({g_tick, 1, false, true});
                g_actions.push_back({g_tick, 1, false, false});
            } else if (g_botState == BotState::Playback) {
                g_playIdx = cp.count;
            }
        } else {
            g_tick = 0;
            g_playIdx = 0;
            g_checkpoints.clear();
            if (g_botState == BotState::Record) {
                g_actions.clear();
            }
        }
    }

    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        g_checkpoints.push_back({g_tick, g_actions.size()});
    }

    void removeLastCheckpoint() {
        PlayLayer::removeLastCheckpoint();
        if (!g_checkpoints.empty()) {
            g_checkpoints.pop_back();
        }
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto win = CCDirector::sharedDirector()->getWinSize();
        auto icon = makeCircleSquareIcon(14.f);
        auto btn = CCMenuItemSpriteExtra::create(icon, this, menu_selector(BotPauseLayer::onOpenMenu));

        auto menu = CCMenu::create();
        menu->addChild(btn);
        menu->setPosition({28.f, win.height - 28.f});
        menu->setZOrder(200);
        this->addChild(menu);
    }

    void onOpenMenu(CCObject*) {
        toggleModOverlay();
    }
};

class $modify(BotMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        if (auto scene = CCDirector::sharedDirector()->getRunningScene()) {
            ensureFloatingButton(scene);
        }
        return true;
    }
};

class $modify(BotGameManager, GameManager) {
    bool isIconUnlocked(int id, IconType type) {
        if (g_unlockAll) return true;
        return GameManager::isIconUnlocked(id, type);
    }

    bool isColorUnlocked(int id, UnlockType type) {
        if (g_unlockAll) return true;
        return GameManager::isColorUnlocked(id, type);
    }
};
