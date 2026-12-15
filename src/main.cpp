#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <algorithm>
#include <cmath>
#include <deque>
#include <random>
#include <string>

using namespace geode::prelude;

namespace {

struct ModConfig {
    bool enabled = true;
    int saveRatePercent = 80;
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
    int phaseGraceTicks = 0;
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
    mod->setSavedValue("save-rate", g_state.cfg.saveRatePercent);
    mod->setSavedValue("orb-assist", g_state.cfg.orbAssist);
    mod->setSavedValue("straight-fly", g_state.cfg.straightFly);
    mod->setSavedValue("straight-percent", g_state.cfg.straightPercent);
}

void loadConfig() {
    auto* mod = Mod::get();
    g_state.cfg.enabled = mod->getSavedValue<bool>("enabled", true);
    g_state.cfg.saveRatePercent = std::clamp<int>(mod->getSavedValue<int64_t>("save-rate", 80), 0, 100);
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
        float panelH = 228.f;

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

        // FILA 2: PORCENTAJE DE SALVADA (0% - 100%, por defecto 80%)
        float row2Y = panelH - 68.f;
        std::string rateTxt = fmt::format("SALVADA: {}%", g_state.cfg.saveRatePercent);
        auto* rateLabel = CCLabelBMFont::create(rateTxt.c_str(), "bigFont.fnt");
        rateLabel->setScale(0.29f);
        rateLabel->setAnchorPoint({0.f, 0.5f});
        rateLabel->setPosition({10.f, row2Y});
        m_container->addChild(rateLabel, 4);

        auto* minus10 = makeBtn("-10", {32.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onRateMinus10));
        minus10->setPosition({panelW - 122.f, row2Y});
        m_menu->addChild(minus10);

        auto* minus5 = makeBtn("-5", {28.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onRateMinus5));
        minus5->setPosition({panelW - 88.f, row2Y});
        m_menu->addChild(minus5);

        auto* plus5 = makeBtn("+5", {28.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onRatePlus5));
        plus5->setPosition({panelW - 56.f, row2Y});
        m_menu->addChild(plus5);

        auto* plus10 = makeBtn("+10", {32.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onRatePlus10));
        plus10->setPosition({panelW - 22.f, row2Y});
        m_menu->addChild(plus10);

        // FILA 3: STRAIGHT-FLY Y AUTO-ORB SEPARADOS
        float row3Y = panelH - 94.f;
        auto* straightBtn = makeBtn(
            g_state.cfg.straightFly ? fmt::format("SF: {}%", g_state.cfg.straightPercent) : "SF: OFF",
            {84.f, 19.f},
            g_state.cfg.straightFly ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.straightFly ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleStraight)
        );
        straightBtn->setPosition({52.f, row3Y});
        m_menu->addChild(straightBtn);

        auto* sfDown = makeBtn("-10", {28.f, 19.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onStraightDown));
        sfDown->setPosition({112.f, row3Y});
        m_menu->addChild(sfDown);

        auto* sfUp = makeBtn("+10", {28.f, 19.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onStraightUp));
        sfUp->setPosition({143.f, row3Y});
        m_menu->addChild(sfUp);

        auto* orbBtn = makeBtn(
            g_state.cfg.orbAssist ? "AUTO-ORB: ON" : "AUTO-ORB: OFF",
            {136.f, 19.f},
            g_state.cfg.orbAssist ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.orbAssist ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleOrb)
        );
        orbBtn->setPosition({panelW - 78.f, row3Y});
        m_menu->addChild(orbBtn);

        // FILA 4: LOG EN TIEMPO REAL
        auto* logBox = CCLayerColor::create({8, 7, 14, 215}, panelW - 20.f, 104.f);
        logBox->setPosition({10.f, 8.f});
        m_container->addChild(logBox, 1);

        std::string stats = fmt::format("SALVADAS REALES: {}", g_state.savedClicksCount);
        auto* statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        statsLabel->setScale(0.28f);
        statsLabel->setAnchorPoint({0.f, 0.5f});
        statsLabel->setPosition({15.f, 103.f});
        m_container->addChild(statsLabel, 4);

        auto* clearBtn = makeBtn("LIMPIAR", {54.f, 15.f}, {28, 20, 36}, accent, menu_selector(AetherOverlay::onClearLogs));
        clearBtn->setPosition({panelW - 42.f, 103.f});
        m_menu->addChild(clearBtn);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(6, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Sin salvadas aun.\n";
        }

        auto* logLabel = CCLabelBMFont::create(combinedLog.c_str(), "chatFont.fnt");
        logLabel->setScale(0.36f);
        logLabel->setAnchorPoint({0.f, 1.f});
        logLabel->setPosition({15.f, 93.f});
        logLabel->setColor({215, 210, 235});
        m_container->addChild(logLabel, 4);
    }

    void onClose(CCObject*) { toggleMenu(false); }

    void onToggleSystem(CCObject*) {
        g_state.cfg.enabled = !g_state.cfg.enabled;
        saveConfig();
        rebuildUI();
    }

    void adjustRate(int delta) {
        g_state.cfg.saveRatePercent = std::clamp(g_state.cfg.saveRatePercent + delta, 0, 100);
        saveConfig();
        rebuildUI();
    }

    void onRateMinus10(CCObject*) { adjustRate(-10); }
    void onRateMinus5(CCObject*) { adjustRate(-5); }
    void onRatePlus5(CCObject*) { adjustRate(5); }
    void onRatePlus10(CCObject*) { adjustRate(10); }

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

std::string getVehicleName(PlayerObject* p) {
    if (!p) return "Cubo";
    if (p->m_isDart) return "Wave";
    if (p->m_isShip) return "Nave";
    if (p->m_isBird) return "UFO";
    if (p->m_isBall) return "Bola";
    if (p->m_isRobot) return "Robot";
    if (p->m_isSpider) return "Arana";
    if (p->m_isSwing) return "Swing";
    return "Cubo";
}

bool rollSaveChance(int percent) {
    if (percent <= 0) return false;
    if (percent >= 100) return true;
    static thread_local std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<int> dist(1, 100);
    return dist(rng) <= percent;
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
        if (btn == PlayerButton::Jump && !g_state.isSimulating) {
            g_state.holdingP1 = true;
            if (this->m_isShip) {
                g_state.shipHoldY = this->getPositionY();
                g_state.shipHoldActive = true;
            }
        }
        PlayerObject::pushButton(btn);
    }

    void releaseButton(PlayerButton btn) {
        if (btn == PlayerButton::Jump && !g_state.isSimulating) {
            g_state.holdingP1 = false;
            g_state.shipHoldActive = false;
        }
        PlayerObject::releaseButton(btn);
    }
};

class $modify(AetherPlayLayerHook, PlayLayer) {
    void resetLevel() {
        g_state.phaseGraceTicks = 0;
        g_state.orbCooldown = 0;
        PlayLayer::resetLevel();
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (!g_state.cfg.enabled || !player || player != m_player1) {
            PlayLayer::destroyPlayer(player, obj);
            return;
        }

        // Si ya estamos en los ticks de salida de una salvada recien ejecutada, evita doble muerte
        if (g_state.phaseGraceTicks > 0) {
            return;
        }

        // Evalua el porcentaje configurado (por defecto 80%)
        if (rollSaveChance(g_state.cfg.saveRatePercent)) {
            auto pPos = player->getPosition();
            float objY = obj ? obj->getPositionY() : pPos.y;
            float gravDir = player->m_isUpsideDown ? -1.0f : 1.0f;

            // Determina si el obstaculo esta arriba o abajo y desvia la trayectoria hacia el lado libre
            float safeDir = (pPos.y >= objY) ? 1.0f : -1.0f;
            float shiftY = (player->m_isDart ? 11.5f : 13.5f) * safeDir;

            player->setPositionY(pPos.y + shiftY);
            player->m_position.y = pPos.y + shiftY;

            if (player->m_isDart) {
                player->m_yVelocity = 0.0;
            } else if (player->m_isShip || player->m_isBird || player->m_isSwing) {
                player->m_yVelocity = 3.2 * safeDir;
            } else {
                // En Cubo/Bola/Robot/Arana impulsa hacia arriba para librar el pincho
                player->m_yVelocity = 8.8 * gravDir;
            }

            g_state.phaseGraceTicks = 14;
            g_state.savedClicksCount++;

            int pct = static_cast<int>(this->getCurrentPercent());
            std::string veh = getVehicleName(player);
            std::string dirTxt = (safeDir > 0.f) ? "Arriba" : "Abajo";
            pushLog(fmt::format("#{} {} {}% ({})", g_state.savedClicksCount, veh, pct, dirTxt));
            return;
        }

        PlayLayer::destroyPlayer(player, obj);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (!g_state.cfg.enabled || !m_player1 || m_isPaused) return;
        if (g_state.phaseGraceTicks > 0) g_state.phaseGraceTicks--;
        if (g_state.orbCooldown > 0) g_state.orbCooldown--;

        // AUTO-ORB: Solo actua cuando TU mantienes presionado encima de un orbe
        if (g_state.cfg.orbAssist && g_state.orbCooldown == 0 && g_state.holdingP1) {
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

        // STRAIGHT-FLY en Nave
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
