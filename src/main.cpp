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
    int bufferTicks = 24;
    bool orbAssist = true;
    bool straightFly = true;
    int straightPercent = 75;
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
    int rescueCooldown = 0;
    int savedClicksCount = 0;
    std::deque<std::string> recentLogs;
};

RuntimeState g_state;

void pushLog(std::string const& msg) {
    g_state.recentLogs.push_front(msg);
    if (g_state.recentLogs.size() > 5) {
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
    g_state.cfg.bufferTicks = std::clamp<int>(mod->getSavedValue<int64_t>("buffer-ticks", 24), 0, 60);
    g_state.cfg.orbAssist = mod->getSavedValue<bool>("orb-assist", true);
    g_state.cfg.straightFly = mod->getSavedValue<bool>("straight-fly", true);
    g_state.cfg.straightPercent = std::clamp<int>(mod->getSavedValue<int64_t>("straight-percent", 75), 0, 100);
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
        lbl->setScale(0.28f);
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
        float panelW = 310.f;
        float panelH = 196.f;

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
        minus5->setPosition({panelW - 102.f, row2Y});
        m_menu->addChild(minus5);

        auto* minus1 = makeBtn("-1", {24.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksMinus1));
        minus1->setPosition({panelW - 74.f, row2Y});
        m_menu->addChild(minus1);

        auto* plus1 = makeBtn("+1", {24.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksPlus1));
        plus1->setPosition({panelW - 48.f, row2Y});
        m_menu->addChild(plus1);

        auto* plus5 = makeBtn("+5", {26.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTicksPlus5));
        plus5->setPosition({panelW - 20.f, row2Y});
        m_menu->addChild(plus5);

        float row3Y = panelH - 94.f;
        auto* straightBtn = makeBtn(
            g_state.cfg.straightFly ? fmt::format("SF: {}%", g_state.cfg.straightPercent) : "SF: OFF",
            {82.f, 19.f},
            g_state.cfg.straightFly ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.straightFly ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleStraight)
        );
        straightBtn->setPosition({51.f, row3Y});
        m_menu->addChild(straightBtn);

        auto* sfDown = makeBtn("-10", {28.f, 19.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onStraightDown));
        sfDown->setPosition({110.f, row3Y});
        m_menu->addChild(sfDown);

        auto* sfUp = makeBtn("+10", {28.f, 19.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onStraightUp));
        sfUp->setPosition({141.f, row3Y});
        m_menu->addChild(sfUp);

        auto* orbBtn = makeBtn(
            g_state.cfg.orbAssist ? "RESCATE/ORB: ON" : "RESCATE/ORB: OFF",
            {136.f, 19.f},
            g_state.cfg.orbAssist ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.orbAssist ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleOrb)
        );
        orbBtn->setPosition({panelW - 78.f, row3Y});
        m_menu->addChild(orbBtn);

        auto* logBox = CCLayerColor::create({8, 7, 14, 215}, panelW - 20.f, 76.f);
        logBox->setPosition({10.f, 8.f});
        m_container->addChild(logBox, 1);

        std::string stats = fmt::format("SALVADAS TOTALES: {}", g_state.savedClicksCount);
        auto* statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        statsLabel->setScale(0.28f);
        statsLabel->setAnchorPoint({0.f, 0.5f});
        statsLabel->setPosition({15.f, 75.f});
        m_container->addChild(statsLabel, 4);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(4, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Sin salvadas aun en esta sesion.\n";
        }

        auto* logLabel = CCLabelBMFont::create(combinedLog.c_str(), "chatFont.fnt");
        logLabel->setScale(0.38f);
        logLabel->setAnchorPoint({0.f, 1.f});
        logLabel->setPosition({15.f, 65.f});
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
        g_state.cfg.bufferTicks = std::clamp(g_state.cfg.bufferTicks + delta, 0, 60);
        saveConfig();
        rebuildUI();
    }

    void onTicksMinus5(CCObject*) { adjustTicks(-5); }
    void onTicksMinus1(CCObject*) { adjustTicks(-1); }
    void onTicksPlus1(CCObject*) { adjustTicks(1); }
    void onTicksPlus5(CCObject*) { adjustTicks(5); }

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

    void onToggleOrb(CCObject*) {
        g_state.cfg.orbAssist = !g_state.cfg.orbAssist;
        saveConfig();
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

struct HitProbeResult {
    bool hit = false;
    float obstacleCenterY = 0.f;
    bool isHazard = false;
};

// Lee las hitboxes reales de pinchos (Hazard) y estructuras/rampas (Solid/Slope)
HitProbeResult probeHitboxes(PlayLayer* pl, PlayerObject* player, float x, float y, bool checkSolids) {
    HitProbeResult res;
    if (!pl || !player || !pl->m_objects) return res;

    // Radio real adaptado al tamano del jugador (normal o mini) y modo Wave
    float scale = player->m_vehicleSize > 0.f ? player->m_vehicleSize : 1.0f;
    float halfW = (player->m_isDart ? 4.5f : 8.5f) * scale;
    float halfH = (player->m_isDart ? 4.5f : 8.5f) * scale;
    CCRect playerBox = {x - halfW, y - halfH, halfW * 2.f, halfH * 2.f};

    for (auto* gObj : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!gObj || gObj->m_isGroupDisabled) continue;
        auto oPos = gObj->getPosition();
        if (std::abs(oPos.x - x) > 70.f || std::abs(oPos.y - y) > 70.f) continue;

        auto t = gObj->m_objectType;
        bool hazard = (t == GameObjectType::Hazard);
        bool solid = checkSolids && (t == GameObjectType::Solid || t == GameObjectType::Slope);

        if (!hazard && !solid) continue;

        CCRect objRect = gObj->getObjectRect();
        if (objRect.size.width <= 0.f || objRect.size.height <= 0.f) {
            objRect = {oPos.x - 14.f, oPos.y - 14.f, 28.f, 28.f};
        }

        // En modos terrestres (Cubo/Bola/Robot/Arana), solo cuenta como choque frontal mortal si golpea el centro vertical
        if (solid && !player->m_isDart && !player->m_isShip && !player->m_isBird && !player->m_isSwing) {
            float verticalOverlap = std::min(playerBox.getMaxY(), objRect.getMaxY()) - std::max(playerBox.getMinY(), objRect.getMinY());
            if (verticalOverlap < 6.0f) continue;
        }

        if (playerBox.intersectsRect(objRect)) {
            res.hit = true;
            res.obstacleCenterY = objRect.getMidY();
            res.isHazard = hazard;
            return res;
        }
    }
    return res;
}

// Simula la trayectoria futura segun el vehiculo activo y devuelve si impacta
HitProbeResult simulateTrajectory(PlayLayer* pl, PlayerObject* player, int ticks, float customVelY, bool overrideVel) {
    HitProbeResult empty;
    if (!pl || !player || ticks <= 0) return empty;

    auto pos = player->getPosition();
    float gravDir = player->m_isUpsideDown ? -1.0f : 1.0f;
    float speedX = static_cast<float>(player->m_playerSpeed) * 10.38f;
    float dt = 1.0f / 240.0f;

    float simX = pos.x;
    float simY = pos.y;

    // 1. Modo WAVE (diagonal pura arriba/abajo)
    if (player->m_isDart) {
        float dir = overrideVel ? customVelY : (g_state.holdingP1 ? 1.0f : -1.0f);
        float velY = speedX * dir * gravDir;
        for (int t = 1; t <= ticks; ++t) {
            simX += speedX * (dt * 60.0f);
            simY += velY * (dt * 60.0f);
            auto hit = probeHitboxes(pl, player, simX, simY, true);
            if (hit.hit) return hit;
        }
        return empty;
    }

    // 2. Modos AEREOS (Nave, UFO, Swing)
    if (player->m_isShip || player->m_isBird || player->m_isSwing) {
        float velY = overrideVel ? customVelY : static_cast<float>(player->m_yVelocity);
        float thrust = (player->m_isShip && g_state.holdingP1) ? (0.85f * gravDir) : (-0.75f * gravDir);
        for (int t = 1; t <= ticks; ++t) {
            simX += speedX * (dt * 60.0f);
            velY += thrust * (dt * 60.0f);
            simY += velY * (dt * 60.0f);
            auto hit = probeHitboxes(pl, player, simX, simY, false);
            if (hit.hit) return hit;
        }
        return empty;
    }

    // 3. Modos TERRESTRES (Cubo, Robot, Bola, Arana)
    float velY = overrideVel ? customVelY : static_cast<float>(player->m_yVelocity);
    float gravity = -0.958f * gravDir;
    for (int t = 1; t <= ticks; ++t) {
        simX += speedX * (dt * 60.0f);
        velY += gravity * (dt * 60.0f);
        simY += velY * (dt * 60.0f);
        auto hit = probeHitboxes(pl, player, simX, simY, true);
        if (hit.hit) return hit;
    }
    return empty;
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
            if (std::abs(oPos.x - pos.x) < 24.0f && std::abs(oPos.y - pos.y) < 24.0f) {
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
        int look = g_state.cfg.bufferTicks;

        if (look > 0) {
            float gravDir = this->m_isUpsideDown ? -1.0f : 1.0f;

            // Si haces clic en Wave y subir te estrella contra algo, pero bajar te salva -> ignora el clic malo
            if (this->m_isDart) {
                if (simulateTrajectory(pl, this, look, 1.0f, true).hit &&
                    !simulateTrajectory(pl, this, look, -1.0f, true).hit) {
                    g_state.holdingP1 = false;
                    g_state.savedClicksCount++;
                    float ms = (look / 240.0f) * 1000.0f;
                    pushLog(fmt::format("#{} Clic Wave bloqueado {}t ({:.0f}ms)", g_state.savedClicksCount, look, ms));
                    return;
                }
            }
            // En cualquier otro vehiculo, si dar este clic lleva a impacto pero esperar te salva -> retiene el clic
            else {
                float jumpImpulse = (this->m_isShip || this->m_isBird || this->m_isSwing)
                    ? (static_cast<float>(this->m_yVelocity) + 4.5f * gravDir)
                    : (11.18f * gravDir);

                if (simulateTrajectory(pl, this, look, jumpImpulse, true).hit &&
                    !simulateTrajectory(pl, this, std::min(look, 18), 0.f, false).hit) {
                    g_state.pendingPress = true;
                    g_state.delayedPressTicks = look;
                    g_state.initialHeldTicks = look;
                    return;
                }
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

        int look = g_state.cfg.bufferTicks;
        float gravDir = m_player1->m_isUpsideDown ? -1.0f : 1.0f;

        // 1. Liberacion de clic retenido en ventana segura
        if (g_state.pendingPress) {
            g_state.delayedPressTicks--;
            int checkWindow = std::max(6, look / 2);
            float testVel = (m_player1->m_isShip || m_player1->m_isBird || m_player1->m_isSwing)
                ? (static_cast<float>(m_player1->m_yVelocity) + 4.5f * gravDir)
                : (11.18f * gravDir);

            bool safeNow = !simulateTrajectory(this, m_player1, checkWindow, testVel, true).hit;
            if (safeNow || g_state.delayedPressTicks <= 0) {
                int savedTicks = std::max(1, g_state.initialHeldTicks - g_state.delayedPressTicks);
                float savedMs = (savedTicks / 240.0f) * 1000.0f;
                g_state.pendingPress = false;
                if (g_state.holdingP1) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    g_state.savedClicksCount++;
                    pushLog(fmt::format("#{} Clic corregido {}t ({:.0f}ms)", g_state.savedClicksCount, savedTicks, savedMs));
                }
            }
        }

        // 2. Correccion universal de trayectoria y rescate en TODOS los vehiculos
        if (g_state.cfg.orbAssist && look > 0 && g_state.rescueCooldown == 0 && !g_state.pendingPress) {
            float savedMs = (look / 240.0f) * 1000.0f;

            // A) WAVE: soltar o pulsar automaticamente antes de tocar rampa/bloque/pincho
            if (m_player1->m_isDart) {
                int wLook = std::clamp(look, 6, 45);
                if (g_state.holdingP1 && simulateTrajectory(this, m_player1, wLook, 1.0f, true).hit &&
                    !simulateTrajectory(this, m_player1, wLook, -1.0f, true).hit) {
                    g_state.isSimulating = true;
                    m_player1->releaseButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    g_state.holdingP1 = false;
                    g_state.rescueCooldown = 12;
                    g_state.savedClicksCount++;
                    pushLog(fmt::format("#{} Wave desvio abajo {}t ({:.0f}ms)", g_state.savedClicksCount, wLook, (wLook / 240.0f) * 1000.0f));
                } else if (!g_state.holdingP1 && simulateTrajectory(this, m_player1, wLook, -1.0f, true).hit &&
                           !simulateTrajectory(this, m_player1, wLook, 1.0f, true).hit) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    g_state.holdingP1 = true;
                    g_state.rescueCooldown = 12;
                    g_state.savedClicksCount++;
                    pushLog(fmt::format("#{} Wave desvio arriba {}t ({:.0f}ms)", g_state.savedClicksCount, wLook, (wLook / 240.0f) * 1000.0f));
                }
            }
            // B) NAVE / UFO / SWING: micro-ajuste sutil de velocidad vertical para librar el borde de la hitbox
            else if (m_player1->m_isShip || m_player1->m_isBird || m_player1->m_isSwing) {
                int aLook = std::clamp(look, 8, 45);
                auto danger = simulateTrajectory(this, m_player1, aLook, 0.f, false);
                if (danger.hit) {
                    float py = m_player1->getPositionY();
                    // Si el obstaculo esta debajo, empuja sutilmente hacia arriba; si esta arriba, hacia abajo
                    float nudgeDir = (py >= danger.obstacleCenterY) ? 1.0f : -1.0f;
                    float nudgeVel = static_cast<float>(m_player1->m_yVelocity) + (2.6f * nudgeDir);
                    if (!simulateTrajectory(this, m_player1, aLook, nudgeVel, true).hit) {
                        m_player1->m_yVelocity = nudgeVel;
                        g_state.rescueCooldown = 14;
                        g_state.savedClicksCount++;
                        pushLog(fmt::format("#{} Desvio aereo {}t ({:.0f}ms)", g_state.savedClicksCount, aLook, (aLook / 240.0f) * 1000.0f));
                    }
                }
            }
            // C) CUBO / ROBOT / BOLA / ARANA: Auto-Orb + salto de rescate o micro-elevacion sutil en el aire
            else {
                if (g_state.holdingP1 && nearActivatableOrb(this, m_player1)) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                    g_state.rescueCooldown = 16;
                    g_state.savedClicksCount++;
                    pushLog(fmt::format("#{} Orbe salvado", g_state.savedClicksCount));
                } else if (m_player1->m_isOnGround) {
                    int gLook = std::clamp(look, 6, 45);
                    if (simulateTrajectory(this, m_player1, gLook, 0.f, false).hit &&
                        !simulateTrajectory(this, m_player1, gLook, 11.18f * gravDir, true).hit) {
                        g_state.isSimulating = true;
                        m_player1->pushButton(PlayerButton::Jump);
                        g_state.isSimulating = false;
                        g_state.rescueCooldown = 20;
                        g_state.savedClicksCount++;
                        pushLog(fmt::format("#{} Salto rescate {}t ({:.0f}ms)", g_state.savedClicksCount, gLook, (gLook / 240.0f) * 1000.0f));
                    }
                } else {
                    // Si ya estas en el aire y vas a rozar la punta de un pincho o bloque, ajusta sutilmente la caida
                    int airLook = std::clamp(look, 6, 30);
                    auto airHit = simulateTrajectory(this, m_player1, airLook, 0.f, false);
                    if (airHit.hit) {
                        float nudgeDir = (m_player1->getPositionY() >= airHit.obstacleCenterY) ? 1.0f : -1.0f;
                        float nudgeVel = static_cast<float>(m_player1->m_yVelocity) + (2.4f * nudgeDir);
                        if (!simulateTrajectory(this, m_player1, airLook, nudgeVel, true).hit) {
                            m_player1->m_yVelocity = nudgeVel;
                            g_state.rescueCooldown = 18;
                            g_state.savedClicksCount++;
                            pushLog(fmt::format("#{} Ajuste en aire {}t ({:.0f}ms)", g_state.savedClicksCount, airLook, savedMs));
                        }
                    }
                }
            }
        }

        // 3. Straight-Fly regulable (0% - 100%) en Nave
        if (g_state.cfg.straightFly && g_state.cfg.straightPercent > 0 && m_player1->m_isShip) {
            double strength = g_state.cfg.straightPercent / 100.0;
            m_player1->m_yVelocity *= (1.0 - (0.14 * strength));
            float rot = m_player1->getRotation();
            m_player1->setRotation(rot * static_cast<float>(1.0 - (0.22 * strength)));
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
