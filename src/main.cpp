#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <algorithm>
#include <cmath>
#include <deque>
#include <string>

using namespace geode::prelude;

namespace {

struct ModConfig {
    bool enabled = true;
    int bufferTicks = 18;
    bool orbAssist = true;
    bool straightFly = true;
    int straightPercent = 75;
    bool pauseOnMenu = true;
};

struct RuntimeState {
    ModConfig cfg;
    bool menuOpen = false;
    bool wasPausedBeforeMenu = false;
    bool isSimulating = false;
    bool holdingP1 = false;
    int delayedPressTicks = 0;
    bool pendingPress = false;
    int rescueCooldown = 0;
    int savedClicksCount = 0;
    double targetShipY = 0.0;
    bool hasTargetShipY = false;
    std::deque<std::string> recentLogs;
};

RuntimeState g_state;

void pushLog(std::string const& msg) {
    g_state.recentLogs.push_front(msg);
    if (g_state.recentLogs.size() > 6) {
        g_state.recentLogs.pop_back();
    }
}

void saveConfig() {
    auto* mod = Mod::get();
    mod->setSavedValue("enabled", g_state.cfg.enabled);
    mod->setSavedValue("buffer-ticks", g_state.cfg.bufferTicks);
    mod->setSavedValue("orb-assist", g_state.cfg.orbAssist);
    mod->setSavedValue("straight-fly", g_state.cfg.straightFly);
    mod->setSavedValue("straight-percent", g_state.cfg.straightPercent);
}

void loadConfig() {
    auto* mod = Mod::get();
    g_state.cfg.enabled = mod->getSavedValue<bool>("enabled", true);
    g_state.cfg.bufferTicks = std::clamp<int>(mod->getSavedValue<int64_t>("buffer-ticks", 18), 0, 60);
    g_state.cfg.orbAssist = mod->getSavedValue<bool>("orb-assist", true);
    g_state.cfg.straightFly = mod->getSavedValue<bool>("straight-fly", true);
    g_state.cfg.straightPercent = std::clamp<int>(mod->getSavedValue<int64_t>("straight-percent", 75), 0, 100);
}

ccColor3B getAccentColor() {
    return Mod::get()->getSettingValue<ccColor3B>("accent-color");
}

ccColor3B getSurfaceColor() {
    return Mod::get()->getSettingValue<ccColor3B>("surface-color");
}

GLubyte getPanelOpacity() {
    return static_cast<GLubyte>(std::clamp<int64_t>(
        Mod::get()->getSettingValue<int64_t>("panel-opacity"), 120, 255
    ));
}

float getPanelScale() {
    return std::clamp<float>(
        static_cast<float>(Mod::get()->getSettingValue<double>("panel-scale")),
        0.7f, 1.4f
    );
}

class ToastBanner : public CCNode {
public:
    static ToastBanner* create(std::string const& title, bool active) {
        auto* ret = new ToastBanner();
        if (ret && ret->init(title, active)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }

    bool init(std::string const& title, bool active) {
        if (!CCNode::init()) return false;

        auto winSize = CCDirector::get()->getWinSize();
        float w = 230.f;
        float h = 34.f;
        this->setContentSize({w, h});
        this->setAnchorPoint({0.5f, 0.5f});
        this->setPosition({winSize.width / 2.f, winSize.height - 28.f});

        auto accent = active ? getAccentColor() : ccColor3B{235, 64, 82};
        auto surface = getSurfaceColor();

        auto* bg = CCLayerColor::create({surface.r, surface.g, surface.b, 240}, w, h);
        this->addChild(bg);

        auto* border = CCDrawNode::create();
        CCPoint rect[4] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
        border->drawPolygon(rect, 4, {0, 0, 0, 0}, 1.5f, ccc4FFromccc3B(accent));
        this->addChild(border, 2);

        auto* bar = CCLayerColor::create({accent.r, accent.g, accent.b, 255}, 5.f, h);
        this->addChild(bar, 3);

        auto* label = CCLabelBMFont::create(title.c_str(), "bigFont.fnt");
        label->setScale(0.36f);
        label->setPosition({w / 2.f + 3.f, h / 2.f});
        label->setColor({245, 242, 255});
        this->addChild(label, 4);

        this->runAction(CCSequence::create(
            CCDelayTime::create(1.1f),
            CCFadeOut::create(0.35f),
            CCRemoveSelf::create(),
            nullptr
        ));
        return true;
    }
};

void showInstantToast(std::string const& text, bool active) {
    if (auto* scene = CCDirector::get()->getRunningScene()) {
        if (auto* old = scene->getChildByID("aetherpulse-toast"_spr)) {
            old->removeFromParent();
        }
        auto* toast = ToastBanner::create(text, active);
        toast->setID("aetherpulse-toast"_spr);
        scene->addChild(toast, 9999);
    }
}

class AetherOverlay : public CCLayer {
protected:
    CCNode* m_container = nullptr;
    CCMenu* m_menu = nullptr;

public:
    static AetherOverlay* create() {
        auto* ret = new AetherOverlay();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }

    bool init() override {
        if (!CCLayer::init()) return false;
        this->setTouchEnabled(true);
        this->rebuildUI();
        return true;
    }

    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -510, true);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!g_state.menuOpen || !m_container) return false;
        auto local = m_container->convertToNodeSpace(touch->getLocation());
        auto size = m_container->getContentSize();
        if (local.x < 0 || local.y < 0 || local.x > size.width || local.y > size.height) {
            toggleMenu(false);
        }
        return true;
    }

    void toggleMenu(bool open) {
        g_state.menuOpen = open;
        this->setVisible(open);

        if (auto* pl = PlayLayer::get()) {
            if (open) {
                g_state.wasPausedBeforeMenu = pl->m_isPaused;
                if (g_state.cfg.pauseOnMenu && !pl->m_isPaused) {
                    pl->pauseGame(false);
                }
            }
        }
        if (open) {
            this->rebuildUI();
        }
    }

    CCMenuItemSpriteExtra* makePillButton(
        std::string const& text,
        CCSize size,
        ccColor3B fill,
        ccColor3B borderCol,
        SEL_MenuHandler callback
    ) {
        auto* node = CCNode::create();
        node->setContentSize(size);

        auto* bg = CCLayerColor::create({fill.r, fill.g, fill.b, 235}, size.width, size.height);
        node->addChild(bg);

        auto* border = CCDrawNode::create();
        CCPoint pts[4] = {{0, 0}, {size.width, 0}, {size.width, size.height}, {0, size.height}};
        border->drawPolygon(pts, 4, {0, 0, 0, 0}, 1.3f, ccc4FFromccc3B(borderCol));
        node->addChild(border, 2);

        auto* lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        lbl->setScale(0.32f);
        lbl->setPosition({size.width / 2.f, size.height / 2.f});
        lbl->setColor({245, 242, 255});
        node->addChild(lbl, 3);

        auto* btn = CCMenuItemSpriteExtra::create(node, this, callback);
        btn->m_scaleMultiplier = 1.04f;
        return btn;
    }

    void rebuildUI() {
        this->removeAllChildren();

        auto winSize = CCDirector::get()->getWinSize();
        float panelW = 450.f;
        float panelH = 292.f;

        auto* dim = CCLayerColor::create({5, 4, 10, 130}, winSize.width, winSize.height);
        this->addChild(dim, 0);

        m_container = CCNode::create();
        m_container->setContentSize({panelW, panelH});
        m_container->setAnchorPoint({0.5f, 0.5f});
        m_container->setPosition({winSize.width / 2.f, winSize.height / 2.f});
        m_container->setScale(getPanelScale());
        this->addChild(m_container, 2);

        auto accent = getAccentColor();
        auto surface = getSurfaceColor();
        auto alpha = getPanelOpacity();

        auto* card = CCLayerColor::create({surface.r, surface.g, surface.b, alpha}, panelW, panelH);
        m_container->addChild(card, 0);

        auto* header = CCLayerColor::create({
            static_cast<GLubyte>(std::min(255, surface.r + 16)),
            static_cast<GLubyte>(std::min(255, surface.g + 12)),
            static_cast<GLubyte>(std::min(255, surface.b + 26)),
            255
        }, panelW, 36.f);
        header->setPosition({0.f, panelH - 36.f});
        m_container->addChild(header, 1);

        auto* frame = CCDrawNode::create();
        CCPoint box[4] = {{0, 0}, {panelW, 0}, {panelW, panelH}, {0, panelH}};
        frame->drawPolygon(box, 4, {0, 0, 0, 0}, 2.0f, ccc4FFromccc3B(accent));
        frame->drawSegment({0.f, panelH - 36.f}, {panelW, panelH - 36.f}, 1.2f, ccc4FFromccc3B(accent));
        m_container->addChild(frame, 3);

        auto* title = CCLabelBMFont::create("AETHERPULSE // 2.2091", "bigFont.fnt");
        title->setScale(0.42f);
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({14.f, panelH - 18.f});
        title->setColor(accent);
        m_container->addChild(title, 4);
auto* hint = CCLabelBMFont::create("[SHIFT] MENU   [C] ON/OFF", "goldFont.fnt");
        hint->setScale(0.32f);
        hint->setAnchorPoint({1.f, 0.5f});
        hint->setPosition({panelW - 44.f, panelH - 18.f});
        m_container->addChild(hint, 4);

        m_menu = CCMenu::create();
        m_menu->setPosition({0.f, 0.f});
        m_container->addChild(m_menu, 5);

        auto* closeBtn = makePillButton("X", {26.f, 24.f}, {45, 18, 28}, {235, 64, 82}, menu_selector(AetherOverlay::onClose));
        closeBtn->setPosition({panelW - 20.f, panelH - 18.f});
        m_menu->addChild(closeBtn);

        ccColor3B stateFill = g_state.cfg.enabled
            ? ccColor3B{static_cast<GLubyte>(accent.r / 3), static_cast<GLubyte>(accent.g / 3), static_cast<GLubyte>(accent.b / 3)}
            : ccColor3B{40, 20, 26};
        ccColor3B stateBorder = g_state.cfg.enabled ? accent : ccColor3B{235, 64, 82};

        auto* toggleBtn = makePillButton(
            g_state.cfg.enabled ? "SISTEMA: ACTIVADO (TECLA C)" : "SISTEMA: DESACTIVADO (TECLA C)",
            {panelW - 28.f, 26.f},
            stateFill,
            stateBorder,
            menu_selector(AetherOverlay::onToggleSystem)
        );
        toggleBtn->setPosition({panelW / 2.f, panelH - 56.f});
        m_menu->addChild(toggleBtn);

        // FILA 2: PREDICCION EN TICKS REALES (0 - 60)
        float row2Y = panelH - 92.f;
        float msDelay = (g_state.cfg.bufferTicks / 240.0f) * 1000.0f;
        std::string tickTxt = fmt::format("TICKS: {} ({:.0f} ms)", g_state.cfg.bufferTicks, msDelay);
        auto* ticksLabel = CCLabelBMFont::create(tickTxt.c_str(), "bigFont.fnt");
        ticksLabel->setScale(0.35f);
        ticksLabel->setAnchorPoint({0.f, 0.5f});
        ticksLabel->setPosition({16.f, row2Y});
        m_container->addChild(ticksLabel, 4);

        auto* minus5 = makePillButton("-5", {34.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksMinus5));
        minus5->setPosition({panelW - 134.f, row2Y});
        m_menu->addChild(minus5);

        auto* minus1 = makePillButton("-1", {30.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksMinus1));
        minus1->setPosition({panelW - 98.f, row2Y});
        m_menu->addChild(minus1);

        auto* plus1 = makePillButton("+1", {30.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksPlus1));
        plus1->setPosition({panelW - 64.f, row2Y});
        m_menu->addChild(plus1);

        auto* plus5 = makePillButton("+5", {34.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksPlus5));
        plus5->setPosition({panelW - 28.f, row2Y});
        m_menu->addChild(plus5);

        // FILA 3: STRAIGHT-FLY REGULABLE (ON/OFF + -10% / +10%)
        float row3Y = panelH - 126.f;
        auto* straightBtn = makePillButton(
            g_state.cfg.straightFly
                ? fmt::format("STRAIGHT-FLY: {}%", g_state.cfg.straightPercent)
                : "STRAIGHT-FLY: OFF",
            {175.f, 23.f},
            g_state.cfg.straightFly ? ccColor3B{28, 22, 46} : ccColor3B{25, 22, 32},
            g_state.cfg.straightFly ? accent : ccColor3B{90, 90, 110},
            menu_selector(AetherOverlay::onToggleStraight)
        );
        straightBtn->setPosition({102.f, row3Y});
        m_menu->addChild(straightBtn);

        auto* sfDown = makePillButton("-10%", {42.f, 23.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onStraightDown));
        sfDown->setPosition({216.f, row3Y});
        m_menu->addChild(sfDown);

        auto* sfUp = makePillButton("+10%", {42.f, 23.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onStraightUp));
        sfUp->setPosition({262.f, row3Y});
        m_menu->addChild(sfUp);

        auto* orbBtn = makePillButton(
            g_state.cfg.orbAssist ? "AUTO-ORB: ON" : "AUTO-ORB: OFF",
            {146.f, 23.f},
            g_state.cfg.orbAssist ? ccColor3B{28, 22, 46} : ccColor3B{25, 22, 32},
            g_state.cfg.orbAssist ? accent : ccColor3B{90, 90, 110},
            menu_selector(AetherOverlay::onToggleOrb)
        );
        orbBtn->setPosition({panelW - 87.f, row3Y});
        m_menu->addChild(orbBtn);

        // FILA 4: TEMAS
        float row4Y = panelH - 160.f;
        auto* themeTitle = CCLabelBMFont::create("TEMA:", "bigFont.fnt");
        themeTitle->setScale(0.32f);
        themeTitle->setAnchorPoint({0.f, 0.5f});
        themeTitle->setPosition({16.f, row4Y});
        m_container->addChild(themeTitle, 4);

        auto* tViolet = makePillButton("VIOLETA", {78.f, 22.f}, {38, 18, 58}, {157, 78, 221}, menu_selector(AetherOverlay::onThemeViolet));
        tViolet->setPosition({110.f, row4Y});
        m_menu->addChild(tViolet);

        auto* tCrimson = makePillButton("CARMESI", {78.f, 22.f}, {54, 16, 26}, {239, 35, 60}, menu_selector(AetherOverlay::onThemeCrimson));
        tCrimson->setPosition({194.f, row4Y});
        m_menu->addChild(tCrimson);

        auto* tCyan = makePillButton("CIAN", {78.f, 22.f}, {14, 42, 54}, {0, 212, 255}, menu_selector(AetherOverlay::onThemeCyan));
        tCyan->setPosition({278.f, row4Y});
        m_menu->addChild(tCyan);

        auto* tEmerald = makePillButton("ESMERALDA", {88.f, 22.f}, {14, 48, 34}, {16, 185, 129}, menu_selector(AetherOverlay::onThemeEmerald));
        tEmerald->setPosition({368.f, row4Y});
        m_menu->addChild(tEmerald);

        // CAJA INFERIOR: ESTADISTICAS Y CONSOLA EN VIVO
        auto* logBox = CCLayerColor::create({8, 7, 14, 210}, panelW - 28.f, 82.f);
        logBox->setPosition({14.f, 12.f});
        m_container->addChild(logBox, 1);

        std::string stats = fmt::format("CLICS SALVADOS: {}  |  TICKS: {}  |  STRAIGHT: {}%",
            g_state.savedClicksCount,
            g_state.cfg.bufferTicks,
            g_state.cfg.straightFly ? g_state.cfg.straightPercent : 0
        );
        auto* statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        statsLabel->setScale(0.32f);
        statsLabel->setAnchorPoint({0.f, 0.5f});
        statsLabel->setPosition({20.f, 82.f});
        m_container->addChild(statsLabel, 4);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(4, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Listo. Ajusta Ticks (0-60) y Straight-Fly (0-100%).\n";
        }

        auto* logLabel = CCLabelBMFont::create(combinedLog.c_str(), "chatFont.fnt");
        logLabel->setScale(0.45f);
        logLabel->setAnchorPoint({0.f, 1.f});
        logLabel->setPosition({20.f, 70.f});
        logLabel->setColor({215, 210, 235});
        m_container->addChild(logLabel, 4);
    }

    void onClose(CCObject*) { toggleMenu(false); }

    void onToggleSystem(CCObject*) {
        g_state.cfg.enabled = !g_state.cfg.enabled;
        saveConfig();
        pushLog(g_state.cfg.enabled ? "Motor predictivo ACTIVADO" : "Motor predictivo DESACTIVADO");
        rebuildUI();
    }

    void adjustTicks(int delta) {
        g_state.cfg.bufferTicks = std::clamp(g_state.cfg.bufferTicks + delta, 0, 60);
        saveConfig();
        pushLog(fmt::format("Prediccion real: {} ticks ({:.0f} ms)", g_state.cfg.bufferTicks, (g_state.cfg.bufferTicks / 240.0f) * 1000.0f));
        rebuildUI();
    }

    void onTicksMinus5(CCObject*) { adjustTicks(-5); }
    void onTicksMinus1(CCObject*) { adjustTicks(-1); }
    void onTicksPlus1(CCObject*) { adjustTicks(1); }
    void onTicksPlus5(CCObject*) { adjustTicks(5); }

    void onToggleStraight(CCObject*) {
        g_state.cfg.straightFly = !g_state.cfg.straightFly;
        saveConfig();
        pushLog(g_state.cfg.straightFly ? fmt::format("Straight-Fly ON ({}%)", g_state.cfg.straightPercent) : "Straight-Fly OFF");
        rebuildUI();
    }

    void adjustStraight(int delta) {
        g_state.cfg.straightFly = true;
        g_state.cfg.straightPercent = std::clamp(g_state.cfg.straightPercent + delta, 0, 100);
        saveConfig();
        pushLog(fmt::format("Fuerza Straight-Fly: {}%", g_state.cfg.straightPercent));
        rebuildUI();
    }

    void onStraightDown(CCObject*) { adjustStraight(-10); }
    void onStraightUp(CCObject*) { adjustStraight(10); }

    void onToggleOrb(CCObject*) {
        g_state.cfg.orbAssist = !g_state.cfg.orbAssist;
        saveConfig();
        pushLog(g_state.cfg.orbAssist ? "Auto-Orb / Rescate ON" : "Auto-Orb / Rescate OFF");
        rebuildUI();
    }

    void applyTheme(ccColor3B accent, ccColor3B surface, std::string const& name) {
        Mod::get()->setSettingValue("accent-color", accent);
        Mod::get()->setSettingValue("surface-color", surface);
        pushLog("Tema: " + name);
        rebuildUI();
    }

    void onThemeViolet(CCObject*) { applyTheme({157, 78, 221}, {15, 12, 24}, "Violeta Neon"); }
    void onThemeCrimson(CCObject*) { applyTheme({239, 35, 60}, {22, 10, 15}, "Carmesi Arcade"); }
    void onThemeCyan(CCObject*) { applyTheme({0, 212, 255}, {10, 18, 26}, "Cian Electrico"); }
    void onThemeEmerald(CCObject*) { applyTheme({16, 185, 129}, {10, 22, 18}, "Esmeralda"); }
};

AetherOverlay* getOrAttachOverlay() {
    auto* scene = CCDirector::get()->getRunningScene();
    if (!scene) return nullptr;

    if (auto* existing = typeinfo_cast<AetherOverlay*>(scene->getChildByID("aetherpulse-overlay"_spr))) {
        return existing;
    }

    auto* overlay = AetherOverlay::create();
    overlay->setID("aetherpulse-overlay"_spr);
    overlay->setVisible(g_state.menuOpen);
    scene->addChild(overlay, 9000);
    return overlay;
}

bool trajectoryHitsHazard(PlayLayer* pl, PlayerObject* player, int ticks, bool simulateJump) {
    if (!pl || !player || !pl->m_objects || ticks <= 0) return false;

    auto pos = player->getPosition();
    float gravDir = player->m_isUpsideDown ? -1.0f : 1.0f;
    float speedX = static_cast<float>(player->m_playerSpeed) * 10.38f;
    float velY = simulateJump ? (11.18f * gravDir) : static_cast<float>(player->m_yVelocity);
    float gravity = -0.958f * gravDir;
    float dt = 1.0f / 240.0f;

    float simX = pos.x;
    float simY = pos.y;

    for (int t = 1; t <= ticks; ++t) {
        simX += speedX * (dt * 60.0f);
        velY += gravity * (dt * 60.0f);
        simY += velY * (dt * 60.0f);

        for (auto* gObj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!gObj || gObj->m_isGroupDisabled) continue;
            auto oPos = gObj->getPosition();
            if (std::abs(oPos.x - simX) > 36.f || std::abs(oPos.y - simY) > 36.f) continue;

            if (gObj->m_objectType == GameObjectType::Hazard) {
                if (std::abs(oPos.x - simX) < 12.5f && std::abs(oPos.y - simY) < 12.5f) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool nearActivatableOrb(PlayLayer* pl, PlayerObject* player) {
    if (!pl || !player || !pl->m_objects) return false;
    auto pos = player->getPosition();

    for (auto* gObj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!gObj || gObj->m_isGroupDisabled) continue;
        auto t = gObj->m_objectType;
        if (t == GameObjectType::YellowJumpRing ||
            t == GameObjectType::PinkJumpRing ||
            t == GameObjectType::RedJumpRing ||
            t == GameObjectType::GravityRing ||
            t == GameObjectType::GreenRing ||
            t == GameObjectType::DashRing ||
            t == GameObjectType::GravityDashRing) {
            auto oPos = gObj->getPosition();
            if (std::abs(oPos.x - pos.x) < 22.0f && std::abs(oPos.y - pos.y) < 22.0f) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

class $modify(AetherKeyboardHook, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        if (down && !repeat) {
            if (key == KEY_Shift || key == KEY_LeftShift || key == KEY_RightShift) {
                if (auto* overlay = getOrAttachOverlay()) {
                    overlay->toggleMenu(!g_state.menuOpen);
                }
                return true;
            }
            if (key == KEY_C) {
                g_state.cfg.enabled = !g_state.cfg.enabled;
                saveConfig();
                std::string msg = g_state.cfg.enabled ? "AETHERPULSE: ACTIVADO" : "AETHERPULSE: DESACTIVADO";
                pushLog(msg);
                showInstantToast(msg, g_state.cfg.enabled);
                if (g_state.menuOpen) {
                    if (auto* overlay = getOrAttachOverlay()) {
                        overlay->rebuildUI();
                    }
                }
                return true;
            }
        }
        return CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);
    }
};

class $modify(AetherPlayerHook, PlayerObject) {
    void pushButton(PlayerButton btn) {
        if (!g_state.cfg.enabled || g_state.isSimulating || btn != PlayerButton::Jump) {
            PlayerObject::pushButton(btn);
            return;
        }

        auto* pl = PlayLayer::get();
        if (!pl || this != pl->m_player1) {
            PlayerObject::pushButton(btn);
            return;
        }

        g_state.holdingP1 = true;

        // Retiene clics prematuros usando los ticks reales configurados (0 - 60)
        if (g_state.cfg.bufferTicks > 0 && trajectoryHitsHazard(pl, this, g_state.cfg.bufferTicks, true)) {
            int safeWait = std::min(g_state.cfg.bufferTicks, 18);
            if (!trajectoryHitsHazard(pl, this, safeWait, false)) {
                g_state.pendingPress = true;
                g_state.delayedPressTicks = g_state.cfg.bufferTicks;
                g_state.savedClicksCount++;
                pushLog(fmt::format("Clic retenido ({} ticks)", g_state.delayedPressTicks));
                return;
            }
        }

        PlayerObject::pushButton(btn);
    }

    void releaseButton(PlayerButton btn) {
        if (btn == PlayerButton::Jump) {
            g_state.holdingP1 = false;
            g_state.pendingPress = false;
        }
        PlayerObject::releaseButton(btn);
    }
};

class $modify(AetherPlayLayerHook, PlayLayer) {
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (!g_state.cfg.enabled || !m_player1 || m_isPaused) return;
        if (g_state.rescueCooldown > 0) g_state.rescueCooldown--;

        // 1. Liberacion en ventana segura segun los ticks configurados
        if (g_state.pendingPress) {
            g_state.delayedPressTicks--;
            int checkWindow = std::max(6, g_state.cfg.bufferTicks / 2);
            bool safeToJumpNow = !trajectoryHitsHazard(this, m_player1, checkWindow, true);
            if (safeToJumpNow || g_state.delayedPressTicks <= 0) {
                g_state.pendingPress = false;
                if (g_state.holdingP1) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    pushLog("Salto ejecutado en ventana segura");
                }
            }
        }

        // 2. Auto-Orb y Salto de Rescate usando los ticks configurados
        if (g_state.cfg.orbAssist && g_state.rescueCooldown == 0 && !g_state.pendingPress) {
            bool isGroundMode = !m_player1->m_isShip && !m_player1->m_isDart && !m_player1->m_isUFO && !m_player1->m_isSwing;
            if (isGroundMode) {
                if (g_state.holdingP1 && nearActivatableOrb(this, m_player1)) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    g_state.rescueCooldown = 18;
                    g_state.savedClicksCount++;
                    pushLog("Orbe activado en timing exacto");
                } else if (m_player1->m_isOnGround && g_state.cfg.bufferTicks > 0) {
                    int look = std::clamp(g_state.cfg.bufferTicks, 6, 45);
                    if (trajectoryHitsHazard(this, m_player1, look, false) &&
                        !trajectoryHitsHazard(this, m_player1, look, true)) {
                        g_state.isSimulating = true;
                        m_player1->pushButton(PlayerButton::Jump);
                        g_state.isSimulating = false;
                        g_state.rescueCooldown = 22;
                        g_state.savedClicksCount++;
                        pushLog(fmt::format("Rescate ejecutado ({}t)", look));
                    }
                }
            }
        }

        // 3. Straight-Fly regulable en vivo (0% - 100%)
        if (g_state.cfg.straightFly && g_state.cfg.straightPercent > 0 &&
            (m_player1->m_isShip || m_player1->m_isDart)) {
            double strength = g_state.cfg.straightPercent / 100.0;
            double vy = m_player1->m_yVelocity;

            // Amortiguacion proporcional a la fuerza elegida (0% = sin efecto, 100% = vuelo ultra recto)
            double damping = 1.0 - (0.14 * strength);
            m_player1->m_yVelocity = vy * damping;

            // Estabilizacion de inclinacion visual y fisica en nave
            if (m_player1->m_isShip) {
                float rot = m_player1->getRotation();
                m_player1->setRotation(rot * static_cast<float>(1.0 - (0.22 * strength)));
            }
        }
    }
};

class $modify(AetherDirectorHook, CCDirector) {
    void willSwitchToScene(CCScene* scene) {
        CCDirector::willSwitchToScene(scene);
        if (!scene) return;

        Loader::get()->queueInMainThread([scene = Ref(scene)]() {
            if (CCDirector::get()->getRunningScene() != scene) return;
            if (!scene->getChildByID("aetherpulse-overlay"_spr)) {
                auto* overlay = AetherOverlay::create();
                overlay->setID("aetherpulse-overlay"_spr);
                overlay->setVisible(g_state.menuOpen);
                scene->addChild(overlay, 9000);
            }
        });
    }
};

$on_mod(Loaded) {
    loadConfig();
    pushLog("AetherPulse listo (Ticks 0-60 y Straight-Fly 0-100%)");
}
