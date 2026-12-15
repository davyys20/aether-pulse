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
    int bufferTicks = 14;
    bool clickFix = true;
    bool orbAssist = true;
    bool straightFly = true;
    int straightPercent = 65;
    bool pauseOnMenu = true;
};

struct RuntimeState {
    ModConfig cfg;
    bool menuOpen = false;
    bool isSimulating = false;
    bool holdingP1 = false;
    int delayedPressTicks = 0;
    int initialHeldTicks = 0;
    bool pendingPress = false;
    int delayedReleaseTicks = 0;
    int initialReleaseTicks = 0;
    bool pendingRelease = false;
    int orbCooldown = 0;
    int savedClicksCount = 0;
    double shipHoldY = 0.0;
    bool shipHoldActive = false;
    std::deque<std::string> recentLogs;
};

RuntimeState g_state;

void pushLog(std::string const& msg) {
    g_state.recentLogs.push_front(msg);
    if (g_state.recentLogs.size() > 8) {
        g_state.recentLogs.pop_back();
    }
}

void saveConfig() {
    auto* mod = Mod::get();
    mod->setSavedValue("enabled", g_state.cfg.enabled);
    mod->setSavedValue("buffer-ticks", g_state.cfg.bufferTicks);
    mod->setSavedValue("click-fix", g_state.cfg.clickFix);
    mod->setSavedValue("orb-assist", g_state.cfg.orbAssist);
    mod->setSavedValue("straight-fly", g_state.cfg.straightFly);
    mod->setSavedValue("straight-percent", g_state.cfg.straightPercent);
}

void loadConfig() {
    auto* mod = Mod::get();
    g_state.cfg.enabled = mod->getSavedValue<bool>("enabled", true);
    g_state.cfg.bufferTicks = std::clamp<int>(mod->getSavedValue<int64_t>("buffer-ticks", 14), 0, 40);
    g_state.cfg.clickFix = mod->getSavedValue<bool>("click-fix", true);
    g_state.cfg.orbAssist = mod->getSavedValue<bool>("orb-assist", true);
    g_state.cfg.straightFly = mod->getSavedValue<bool>("straight-fly", true);
    g_state.cfg.straightPercent = std::clamp<int>(mod->getSavedValue<int64_t>("straight-percent", 65), 0, 100);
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
        float w = 185.f;
        float h = 26.f;
        this->setContentSize({w, h});
        this->setAnchorPoint({0.5f, 0.5f});
        this->setPosition({winSize.width / 2.f, winSize.height - 22.f});

        ccColor3B accent = active ? ccColor3B{157, 78, 221} : ccColor3B{235, 64, 82};

        auto* bg = CCLayerColor::create({12, 10, 20, 235}, w, h);
        this->addChild(bg);

        auto* border = CCDrawNode::create();
        CCPoint rect[4] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
        border->drawPolygon(rect, 4, {0, 0, 0, 0}, 1.3f, ccc4FFromccc3B(accent));
        this->addChild(border, 2);

        auto* label = CCLabelBMFont::create(title.c_str(), "bigFont.fnt");
        label->setScale(0.30f);
        label->setPosition({w / 2.f, h / 2.f});
        label->setColor({245, 242, 255});
        this->addChild(label, 3);

        this->runAction(CCSequence::create(
            CCDelayTime::create(0.9f),
            CCFadeOut::create(0.3f),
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
            if (open && g_state.cfg.pauseOnMenu && !pl->m_isPaused) {
                pl->pauseGame(false);
            }
        }
        if (open) {
            this->rebuildUI();
        }
    }

    CCMenuItemSpriteExtra* makeBtn(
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
        border->drawPolygon(pts, 4, {0, 0, 0, 0}, 1.2f, ccc4FFromccc3B(borderCol));
        node->addChild(border, 2);

        auto* lbl = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        lbl->setScale(0.27f);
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
        float panelW = 316.f;
        float panelH = 238.f;

        auto* dim = CCLayerColor::create({5, 4, 10, 110}, winSize.width, winSize.height);
        this->addChild(dim, 0);

        m_container = CCNode::create();
        m_container->setContentSize({panelW, panelH});
        m_container->setAnchorPoint({0.5f, 0.5f});
        m_container->setPosition({winSize.width / 2.f, winSize.height / 2.f});
        this->addChild(m_container, 2);

        ccColor3B accent = {157, 78, 221};
        ccColor3B surface = {13, 11, 22};

        auto* card = CCLayerColor::create({surface.r, surface.g, surface.b, 240}, panelW, panelH);
        m_container->addChild(card, 0);

        auto* header = CCLayerColor::create({24, 18, 40, 255}, panelW, 26.f);
        header->setPosition({0.f, panelH - 26.f});
        m_container->addChild(header, 1);

        auto* frame = CCDrawNode::create();
        CCPoint box[4] = {{0, 0}, {panelW, 0}, {panelW, panelH}, {0, panelH}};
        frame->drawPolygon(box, 4, {0, 0, 0, 0}, 1.6f, ccc4FFromccc3B(accent));
        frame->drawSegment({0.f, panelH - 26.f}, {panelW, panelH - 26.f}, 1.0f, ccc4FFromccc3B(accent));
        m_container->addChild(frame, 3);

        auto* title = CCLabelBMFont::create("AETHERPULSE [A]", "bigFont.fnt");
        title->setScale(0.32f);
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({10.f, panelH - 13.f});
        title->setColor(accent);
        m_container->addChild(title, 4);

        m_menu = CCMenu::create();
        m_menu->setPosition({0.f, 0.f});
        m_container->addChild(m_menu, 5);
auto* closeBtn = makeBtn("X", {20.f, 18.f}, {45, 18, 28}, {235, 64, 82}, menu_selector(AetherOverlay::onClose));
        closeBtn->setPosition({panelW - 14.f, panelH - 13.f});
        m_menu->addChild(closeBtn);

        ccColor3B stateFill = g_state.cfg.enabled ? ccColor3B{42, 22, 64} : ccColor3B{44, 18, 24};
        ccColor3B stateBorder = g_state.cfg.enabled ? accent : ccColor3B{235, 64, 82};

        auto* toggleBtn = makeBtn(
            g_state.cfg.enabled ? "ACTIVO [C]" : "APAGADO [C]",
            {panelW - 20.f, 20.f},
            stateFill,
            stateBorder,
            menu_selector(AetherOverlay::onToggleSystem)
        );
        toggleBtn->setPosition({panelW / 2.f, panelH - 41.f});
        m_menu->addChild(toggleBtn);

        float row2Y = panelH - 68.f;
        float msDelay = (g_state.cfg.bufferTicks / 240.0f) * 1000.0f;
        std::string tickTxt = fmt::format("TICKS: {} ({:.0f}ms)", g_state.cfg.bufferTicks, msDelay);
        auto* ticksLabel = CCLabelBMFont::create(tickTxt.c_str(), "bigFont.fnt");
        ticksLabel->setScale(0.28f);
        ticksLabel->setAnchorPoint({0.f, 0.5f});
        ticksLabel->setPosition({10.f, row2Y});
        m_container->addChild(ticksLabel, 4);

        auto* minus5 = makeBtn("-5", {26.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksMinus5));
        minus5->setPosition({panelW - 104.f, row2Y});
        m_menu->addChild(minus5);

        auto* minus1 = makeBtn("-1", {24.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksMinus1));
        minus1->setPosition({panelW - 76.f, row2Y});
        m_menu->addChild(minus1);

        auto* plus1 = makeBtn("+1", {24.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksPlus1));
        plus1->setPosition({panelW - 50.f, row2Y});
        m_menu->addChild(plus1);

        auto* plus5 = makeBtn("+5", {26.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksPlus5));
        plus5->setPosition({panelW - 22.f, row2Y});
        m_menu->addChild(plus5);

        float row3Y = panelH - 93.f;
        auto* fixBtn = makeBtn(
            g_state.cfg.clickFix ? "CLICK FIX: ON" : "CLICK FIX: OFF",
            {144.f, 19.f},
            g_state.cfg.clickFix ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.clickFix ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleClickFix)
        );
        fixBtn->setPosition({82.f, row3Y});
        m_menu->addChild(fixBtn);

        auto* orbBtn = makeBtn(
            g_state.cfg.orbAssist ? "AUTO-ORB: ON" : "AUTO-ORB: OFF",
            {144.f, 19.f},
            g_state.cfg.orbAssist ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.orbAssist ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleOrb)
        );
        orbBtn->setPosition({panelW - 82.f, row3Y});
        m_menu->addChild(orbBtn);

        float row4Y = panelH - 117.f;
        auto* straightBtn = makeBtn(
            g_state.cfg.straightFly ? fmt::format("STRAIGHT-FLY: {}%", g_state.cfg.straightPercent) : "STRAIGHT-FLY: OFF",
            {196.f, 19.f},
            g_state.cfg.straightFly ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.straightFly ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleStraight)
        );
        straightBtn->setPosition({108.f, row4Y});
        m_menu->addChild(straightBtn);

        auto* sfDown = makeBtn("-10%", {44.f, 19.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onStraightDown));
        sfDown->setPosition({panelW - 80.f, row4Y});
        m_menu->addChild(sfDown);

        auto* sfUp = makeBtn("+10%", {44.f, 19.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onStraightUp));
        sfUp->setPosition({panelW - 32.f, row4Y});
        m_menu->addChild(sfUp);

        auto* logBox = CCLayerColor::create({8, 7, 14, 215}, panelW - 20.f, 96.f);
        logBox->setPosition({10.f, 8.f});
        m_container->addChild(logBox, 1);

        std::string stats = fmt::format("CLICS CORREGIDOS: {}", g_state.savedClicksCount);
        auto* statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        statsLabel->setScale(0.28f);
        statsLabel->setAnchorPoint({0.f, 0.5f});
        statsLabel->setPosition({15.f, 95.f});
        m_container->addChild(statsLabel, 4);

        auto* clearBtn = makeBtn("LIMPIAR", {54.f, 15.f}, {28, 20, 36}, accent, menu_selector(AetherOverlay::onClearLogs));
        clearBtn->setPosition({panelW - 42.f, 95.f});
        m_menu->addChild(clearBtn);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(6, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Sin correcciones aun.\n";
        }

        auto* logLabel = CCLabelBMFont::create(combinedLog.c_str(), "chatFont.fnt");
        logLabel->setScale(0.36f);
        logLabel->setAnchorPoint({0.f, 1.f});
        logLabel->setPosition({15.f, 85.f});
        logLabel->setColor({215, 210, 235});
        m_container->addChild(logLabel, 4);
    }

    void onClose(CCObject*) { toggleMenu(false); }

    void onToggleSystem(CCObject*) {
        g_state.cfg.enabled = !g_state.cfg.enabled;
        saveConfig();
        rebuildUI();
    }

    void adjustTicks(int delta) {
        g_state.cfg.bufferTicks = std::clamp(g_state.cfg.bufferTicks + delta, 0, 40);
        saveConfig();
        rebuildUI();
    }

    void onTicksMinus5(CCObject*) { adjustTicks(-5); }
    void onTicksMinus1(CCObject*) { adjustTicks(-1); }
    void onTicksPlus1(CCObject*) { adjustTicks(1); }
    void onTicksPlus5(CCObject*) { adjustTicks(5); }

    void onToggleClickFix(CCObject*) {
        g_state.cfg.clickFix = !g_state.cfg.clickFix;
        saveConfig();
        rebuildUI();
    }

    void onToggleOrb(CCObject*) {
        g_state.cfg.orbAssist = !g_state.cfg.orbAssist;
        saveConfig();
        rebuildUI();
    }

    void onToggleStraight(CCObject*) {
        g_state.cfg.straightFly = !g_state.cfg.straightFly;
        saveConfig();
        rebuildUI();
    }

    void adjustStraight(int delta) {
        g_state.cfg.straightFly = true;
        g_state.cfg.straightPercent = std::clamp(g_state.cfg.straightPercent + delta, 0, 100);
        saveConfig();
        rebuildUI();
    }

    void onStraightDown(CCObject*) { adjustStraight(-10); }
    void onStraightUp(CCObject*) { adjustStraight(10); }

    void onClearLogs(CCObject*) {
        g_state.recentLogs.clear();
        g_state.savedClicksCount = 0;
        rebuildUI();
    }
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

// Lee la hitbox real de Hazard (pinchos/sierras) y Slope/Solid en Wave
bool rectHitsObstacle(PlayLayer* pl, CCRect const& pRect, bool checkSolids) {
    if (!pl || !pl->m_objects) return false;
    float cx = pRect.getMidX();
    float cy = pRect.getMidY();

    for (auto* gObj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!gObj || gObj->m_isGroupDisabled) continue;
        auto oPos = gObj->getPosition();
        if (std::abs(oPos.x - cx) > 55.f || std::abs(oPos.y - cy) > 55.f) continue;

        auto t = gObj->m_objectType;
        bool isHazard = (t == GameObjectType::Hazard);
        bool isSolid = checkSolids && (t == GameObjectType::Slope || t == GameObjectType::Solid);
        if (!isHazard && !isSolid) continue;

        CCRect hRect = gObj->getObjectRect();
        if (hRect.size.width <= 0.f || hRect.size.height <= 0.f) {
            hRect = {oPos.x - 8.f, oPos.y - 8.f, 16.f, 16.f};
        }

        if (pRect.intersectsRect(hRect)) {
            return true;
        }
    }
    return false;
}

// Evalua la trayectoria futura en Wave (diagonal) o en salto terrestre
bool pathHitsObstacle(PlayLayer* pl, PlayerObject* player, int ticks, bool goingUpOrJumping) {
    if (!pl || !player || ticks <= 0) return false;

    auto pos = player->getPosition();
    float gravDir = player->m_isUpsideDown ? -1.0f : 1.0f;
    float speedX = static_cast<float>(player->m_playerSpeed) * 10.38f;
    float dt = 1.0f / 240.0f;

    float scale = player->m_vehicleSize > 0.f ? player->m_vehicleSize : 1.0f;
    float half = (player->m_isDart ? 4.2f : 7.0f) * scale;

    float simX = pos.x;
    float simY = pos.y;

    if (player->m_isDart) {
        float dir = (goingUpOrJumping ? 1.0f : -1.0f) * gravDir;
        float velY = speedX * dir;
        for (int t = 1; t <= ticks; ++t) {
            simX += speedX * (dt * 60.0f);
            simY += velY * (dt * 60.0f);
            CCRect pRect = {simX - half, simY - half, half * 2.f, half * 2.f};
            if (rectHitsObstacle(pl, pRect, true)) return true;
        }
        return false;
    }

    float velY = goingUpOrJumping ? (11.18f * gravDir) : static_cast<float>(player->m_yVelocity);
    float gravity = -0.958f * gravDir;

    for (int t = 1; t <= ticks; ++t) {
        simX += speedX * (dt * 60.0f);
        velY += gravity * (dt * 60.0f);
        simY += velY * (dt * 60.0f);
        CCRect pRect = {simX - half, simY - half, half * 2.f, half * 2.f};
        if (rectHitsObstacle(pl, pRect, false)) return true;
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
            if (std::abs(oPos.x - pos.x) < 18.0f && std::abs(oPos.y - pos.y) < 18.0f) {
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
            if (key == KEY_A) {
                if (auto* overlay = getOrAttachOverlay()) {
                    overlay->toggleMenu(!g_state.menuOpen);
                }
                return true;
            }
            if (key == KEY_C) {
                g_state.cfg.enabled = !g_state.cfg.enabled;
                saveConfig();
                showInstantToast(g_state.cfg.enabled ? "AETHERPULSE: ON" : "AETHERPULSE: OFF", g_state.cfg.enabled);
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
        g_state.pendingRelease = false;

        if (this->m_isShip) {
            g_state.shipHoldY = this->getPositionY();
            g_state.shipHoldActive = true;
        }

        int look = g_state.cfg.bufferTicks;
        if (g_state.cfg.clickFix && look > 0) {
            // 1. WAVE: Si pulsas muy pronto para subir y vas a rozar la punta superior,
            // retiene tu subida hasta 12 ticks hasta pasar la punta limpia
            if (this->m_isDart) {
                int wLook = std::clamp(look, 4, 24);
                if (pathHitsObstacle(pl, this, wLook, true) && !pathHitsObstacle(pl, this, std::min(wLook, 10), false)) {
                    int holdTicks = std::min(wLook, 12);
                    g_state.pendingPress = true;
                    g_state.delayedPressTicks = holdTicks;
                    g_state.initialHeldTicks = holdTicks;
                    return;
                }
            }
            // 2. CUBO/ROBOT/BOLA/ARANA: Retiene clics prematuros (tope 16 ticks para no "jalar")
            else if (!this->m_isShip && !this->m_isBird && !this->m_isSwing && this->m_isOnGround) {
                int maxHold = std::min(look, 16);
                if (pathHitsObstacle(pl, this, look, true) && !pathHitsObstacle(pl, this, maxHold, false)) {
                    g_state.pendingPress = true;
                    g_state.delayedPressTicks = maxHold;
                    g_state.initialHeldTicks = maxHold;
                    return;
                }
            }
        }

        PlayerObject::pushButton(btn);
    }

    void releaseButton(PlayerButton btn) {
        if (!g_state.cfg.enabled || g_state.isSimulating || btn != PlayerButton::Jump) {
            if (btn == PlayerButton::Jump) {
                g_state.holdingP1 = false;
                g_state.pendingPress = false;
                g_state.pendingRelease = false;
                g_state.shipHoldActive = false;
            }
            PlayerObject::releaseButton(btn);
            return;
        }

        auto* pl = PlayLayer::get();
        if (!pl || this != pl->m_player1) {
            PlayerObject::releaseButton(btn);
            return;
        }

        g_state.holdingP1 = false;
        g_state.pendingPress = false;
        g_state.shipHoldActive = false;

        // WAVE: Si soltaste un poco antes de tiempo y bajar ya te estrella contra la punta inferior,
        // aguanta la bajada hasta 12 ticks para librar la punta y luego baja solo
        int look = g_state.cfg.bufferTicks;
        if (g_state.cfg.clickFix && this->m_isDart && look > 0) {
            int wLook = std::clamp(look, 4, 24);
            if (pathHitsObstacle(pl, this, wLook, false) && !pathHitsObstacle(pl, this, std::min(wLook, 10), true)) {
                int holdTicks = std::min(wLook, 12);
                g_state.pendingRelease = true;
                g_state.delayedReleaseTicks = holdTicks;
                g_state.initialReleaseTicks = holdTicks;
                return;
            }
        }

        PlayerObject::releaseButton(btn);
    }
};

class $modify(AetherPlayLayerHook, PlayLayer) {
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (!g_state.cfg.enabled || !m_player1 || m_isPaused) return;
        if (g_state.orbCooldown > 0) g_state.orbCooldown--;

        // 1. Liberar subida retenida (Wave o Salto) cuando ya paso la esquina peligrosa
        if (g_state.cfg.clickFix && g_state.pendingPress) {
            g_state.delayedPressTicks--;
            int checkWin = std::max(6, g_state.cfg.bufferTicks / 2);
            bool safeNow = !pathHitsObstacle(this, m_player1, checkWin, true);
            if (safeNow || g_state.delayedPressTicks <= 0) {
                int savedTicks = std::max(1, g_state.initialHeldTicks - g_state.delayedPressTicks);
                float savedMs = (savedTicks / 240.0f) * 1000.0f;
                g_state.pendingPress = false;
                if (g_state.holdingP1) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    g_state.savedClicksCount++;
                    pushLog(fmt::format("#{} Subida ajustada {}t ({:.0f}ms)", g_state.savedClicksCount, savedTicks, savedMs));
                }
            }
        }

        // 2. Liberar bajada retenida en Wave cuando ya paso la punta inferior
        if (g_state.cfg.clickFix && g_state.pendingRelease) {
            g_state.delayedReleaseTicks--;
            int checkWin = std::max(6, g_state.cfg.bufferTicks / 2);
            bool safeDownNow = !pathHitsObstacle(this, m_player1, checkWin, false);
            if (safeDownNow || g_state.delayedReleaseTicks <= 0) {
                int savedTicks = std::max(1, g_state.initialReleaseTicks - g_state.delayedReleaseTicks);
                float savedMs = (savedTicks / 240.0f) * 1000.0f;
                g_state.pendingRelease = false;
                g_state.isSimulating = true;
                m_player1->releaseButton(PlayerButton::Jump);
                g_state.isSimulating = false;
                g_state.savedClicksCount++;
                pushLog(fmt::format("#{} Bajada Wave {}t ({:.0f}ms)", g_state.savedClicksCount, savedTicks, savedMs));
            }
        }

        // 3. AUTO-ORB: Solo dispara si mantienes presionado encima de un orbe
        if (g_state.cfg.orbAssist && g_state.orbCooldown == 0 && g_state.holdingP1 && !g_state.pendingPress) {
            bool isOrbVehicle = !m_player1->m_isShip && !m_player1->m_isDart && !m_player1->m_isBird && !m_player1->m_isSwing;
            if (isOrbVehicle && !m_player1->m_isOnGround && nearActivatableOrb(this, m_player1)) {
                g_state.isSimulating = true;
                m_player1->pushButton(PlayerButton::Jump);
                g_state.isSimulating = false;
                g_state.orbCooldown = 28;
                g_state.savedClicksCount++;
                pushLog(fmt::format("#{} Orbe activado", g_state.savedClicksCount));
            }
        }

        // 4. STRAIGHT-FLY en Nave
        if (g_state.cfg.straightFly && g_state.cfg.straightPercent > 0 && m_player1->m_isShip) {
            double strength = g_state.cfg.straightPercent / 100.0;
            if (g_state.shipHoldActive) {
                double errY = g_state.shipHoldY - m_player1->getPositionY();
                double targetVy = std::clamp(errY * 0.25, -4.5, 4.5);
                m_player1->m_yVelocity = m_player1->m_yVelocity * (1.0 - 0.12 * strength) + targetVy * (0.12 * strength);
            }
            float rot = m_player1->getRotation();
            m_player1->setRotation(rot * static_cast<float>(1.0 - (0.14 * strength)));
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
}
