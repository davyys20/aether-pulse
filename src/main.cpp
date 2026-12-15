#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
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
    int bufferTicks = 16;
    bool bufferAssist = true;
    bool orbAssist = true;
    bool straightFly = true;
    int straightPercent = 70;
    bool pauseOnMenu = true;
};

struct RuntimeState {
    ModConfig cfg;
    bool menuOpen = false;
    bool isSimulating = false;
    bool holdingP1 = false;

    int queuedJumpTicks = 0;
    int initialQueuedTicks = 0;
    int coyoteTicks = 0;
    bool jumpedSinceGrounded = false;
    int orbCooldown = 0;
    int savedCount = 0;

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
    mod->setSavedValue("buffer-assist", g_state.cfg.bufferAssist);
    mod->setSavedValue("orb-assist", g_state.cfg.orbAssist);
    mod->setSavedValue("straight-fly", g_state.cfg.straightFly);
    mod->setSavedValue("straight-percent", g_state.cfg.straightPercent);
}

void loadConfig() {
    auto* mod = Mod::get();
    g_state.cfg.enabled = mod->getSavedValue<bool>("enabled", true);
    g_state.cfg.bufferTicks = std::clamp<int>(mod->getSavedValue<int64_t>("buffer-ticks", 16), 0, 36);
    g_state.cfg.bufferAssist = mod->getSavedValue<bool>("buffer-assist", true);
    g_state.cfg.orbAssist = mod->getSavedValue<bool>("orb-assist", true);
    g_state.cfg.straightFly = mod->getSavedValue<bool>("straight-fly", true);
    g_state.cfg.straightPercent = std::clamp<int>(mod->getSavedValue<int64_t>("straight-percent", 70), 0, 100);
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
        std::string tickTxt = fmt::format("BUFFER: {}t ({:.0f}ms)", g_state.cfg.bufferTicks, msDelay);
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
        auto* bufBtn = makeBtn(
            g_state.cfg.bufferAssist ? "CLICK BUFFER: ON" : "CLICK BUFFER: OFF",
            {146.f, 19.f},
            g_state.cfg.bufferAssist ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.bufferAssist ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleBuffer)
        );
        bufBtn->setPosition({83.f, row3Y});
        m_menu->addChild(bufBtn);

        auto* orbBtn = makeBtn(
            g_state.cfg.orbAssist ? "AUTO-ORB: ON" : "AUTO-ORB: OFF",
            {142.f, 19.f},
            g_state.cfg.orbAssist ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.orbAssist ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleOrb)
        );
        orbBtn->setPosition({panelW - 81.f, row3Y});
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

        std::string stats = fmt::format("CLICS ASISTIDOS: {}", g_state.savedCount);
        auto* statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        statsLabel->setScale(0.28f);
        statsLabel->setAnchorPoint({0.f, 0.5f});
        statsLabel->setPosition({15.f, 95.f});
        m_container->addChild(statsLabel, 4);

        auto* clearBtn = makeBtn("LIMPIAR", {54.f, 15.f}, {28, 20, 36}, accent, menu_selector(AetherOverlay::onClearLogs));
        clearBtn->setPosition({panelW - 42.f, 95.f});
        m_menu->addChild(clearBtn);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(5, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Listo. Sin clics asistidos aun.\n";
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
        g_state.cfg.bufferTicks = std::clamp(g_state.cfg.bufferTicks + delta, 0, 36);
        saveConfig();
        rebuildUI();
    }

    void onTicksMinus5(CCObject*) { adjustTicks(-5); }
    void onTicksMinus1(CCObject*) { adjustTicks(-1); }
    void onTicksPlus1(CCObject*) { adjustTicks(1); }
    void onTicksPlus5(CCObject*) { adjustTicks(5); }

    void onToggleBuffer(CCObject*) {
        g_state.cfg.bufferAssist = !g_state.cfg.bufferAssist;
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
        g_state.savedCount = 0;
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

bool isGroundJumpVehicle(PlayerObject* p) {
    if (!p) return false;
    return !p->m_isShip && !p->m_isDart && !p->m_isBird && !p->m_isSwing;
}

bool nearActivatableOrb(GJBaseGameLayer* game, PlayerObject* player) {
    if (!game || !player) return false;
    auto pos = player->getPosition();

    auto isOrbObj = [&](GameObject* gObj) -> bool {
        if (!gObj || gObj->m_isGroupDisabled || gObj->m_isHide) return false;
        auto t = gObj->m_objectType;
        if (t == GameObjectType::YellowJumpRing ||
            t == GameObjectType::PinkJumpRing ||
            t == GameObjectType::RedJumpRing ||
            t == GameObjectType::GravityRing ||
            t == GameObjectType::GreenRing ||
            t == GameObjectType::DashRing ||
            t == GameObjectType::GravityDashRing) {
            auto oPos = gObj->getPosition();
            if (std::abs(oPos.x - pos.x) <= 23.0f && std::abs(oPos.y - pos.y) <= 23.0f) {
                return true;
            }
        }
        return false;
    };

    if (!game->m_sections.empty()) {
        int secIdx = std::max(0, static_cast<int>(pos.x / 100.0f));
        int totalSecs = static_cast<int>(game->m_sections.size());
        for (int s = std::max(0, secIdx - 1); s <= std::min(totalSecs - 1, secIdx + 1); ++s) {
            auto* subVec = game->m_sections[s];
            if (!subVec) continue;
            for (auto* innerVec : *subVec) {
                if (!innerVec) continue;
                for (auto* gObj : *innerVec) {
                    if (isOrbObj(gObj)) return true;
                }
            }
        }
    } else if (game->m_objects) {
        for (auto* gObj : CCArrayExt<GameObject*>(game->m_objects)) {
            if (isOrbObj(gObj)) return true;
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

// Hook real de entrada en GD 2.2091 (captura Mouse, Espacio y Flecha Arriba)
class $modify(AetherBaseGameHook, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        if (!g_state.cfg.enabled || g_state.isSimulating || !isPlayer1 || button != 1 || !m_player1) {
            GJBaseGameLayer::handleButton(down, button, isPlayer1);
            return;
        }

        if (down) {
            g_state.holdingP1 = true;

            if (m_player1->m_isShip) {
                g_state.shipHoldY = m_player1->getPositionY();
                g_state.shipHoldActive = true;
            }

            if (g_state.cfg.bufferAssist && isGroundJumpVehicle(m_player1)) {
                if (m_player1->m_isOnGround) {
                    g_state.jumpedSinceGrounded = true;
                    g_state.coyoteTicks = 0;
                } else {
                    // 1. COYOTE-TIME (hasta 10 ticks despues de dejar el borde)
                    if (!g_state.jumpedSinceGrounded && g_state.coyoteTicks > 0) {
                        int lateTicks = 11 - g_state.coyoteTicks;
                        g_state.coyoteTicks = 0;
                        g_state.jumpedSinceGrounded = true;

                        float gravDir = m_player1->m_isUpsideDown ? -1.0f : 1.0f;
                        m_player1->m_yVelocity = 11.18 * gravDir;
                        g_state.savedCount++;
                        pushLog(fmt::format("#{} Coyote borde (+{}t)", g_state.savedCount, lateTicks));
                        return;
                    }

                    // 2. INPUT BUFFER: Guarda tu clic anticipado para soltarlo al tocar suelo u orbe
                    if (g_state.cfg.bufferTicks > 0 && !nearActivatableOrb(this, m_player1)) {
                        g_state.queuedJumpTicks = g_state.cfg.bufferTicks;
                        g_state.initialQueuedTicks = g_state.cfg.bufferTicks;
                    }
                }
            }
        } else {
            g_state.holdingP1 = false;
            g_state.shipHoldActive = false;
        }

        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    // Corre exactamente a 240 TPS con el motor de fisica
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);

        if (!g_state.cfg.enabled || !m_player1) return;
        if (g_state.orbCooldown > 0) g_state.orbCooldown--;

        bool isGroundVeh = isGroundJumpVehicle(m_player1);

        if (isGroundVeh) {
            if (m_player1->m_isOnGround) {
                g_state.coyoteTicks = 10;
                g_state.jumpedSinceGrounded = false;
            } else if (g_state.coyoteTicks > 0) {
                g_state.coyoteTicks--;
            }
        } else {
            g_state.queuedJumpTicks = 0;
            g_state.coyoteTicks = 0;
        }

        // 1. CLICK BUFFER: Dispara el clic en el primer tick exacto en que aterrizas o tocas orbe
        if (g_state.cfg.bufferAssist && isGroundVeh && g_state.queuedJumpTicks > 0) {
            bool hitOrb = nearActivatableOrb(this, m_player1) && g_state.orbCooldown == 0;
            bool landed = m_player1->m_isOnGround;

            if (landed || hitOrb) {
                int earlyTicks = std::max(1, g_state.initialQueuedTicks - g_state.queuedJumpTicks + 1);
                float earlyMs = (earlyTicks / 240.0f) * 1000.0f;
                g_state.queuedJumpTicks = 0;

                if (hitOrb) g_state.orbCooldown = 24;
                if (landed) g_state.jumpedSinceGrounded = true;

                g_state.isSimulating = true;
                this->handleButton(true, 1, true);
                g_state.isSimulating = false;

                g_state.savedCount++;
                pushLog(fmt::format("#{} Buffer {} (-{}t / {:.0f}ms)",
                    g_state.savedCount,
                    hitOrb ? "Orbe" : "Suelo",
                    earlyTicks,
                    earlyMs
                ));
            } else {
                g_state.queuedJumpTicks--;
            }
        }

        // 2. AUTO-ORB: Si mantienes presionado encima de un orbe en el aire, lo activa al instante
        if (g_state.cfg.orbAssist && isGroundVeh && g_state.orbCooldown == 0 &&
            g_state.holdingP1 && !m_player1->m_isOnGround && g_state.queuedJumpTicks == 0) {
            if (nearActivatableOrb(this, m_player1)) {
                g_state.orbCooldown = 26;
                g_state.isSimulating = true;
                this->handleButton(true, 1, true);
                g_state.isSimulating = false;
                g_state.savedCount++;
                pushLog(fmt::format("#{} Auto-Orb activado", g_state.savedCount));
            }
        }

        // 3. STRAIGHT-FLY en Nave a 240 TPS reales
        if (g_state.cfg.straightFly && g_state.cfg.straightPercent > 0 && m_player1->m_isShip) {
            double strength = g_state.cfg.straightPercent / 100.0;
            if (g_state.shipHoldActive) {
                double errY = g_state.shipHoldY - m_player1->getPositionY();
                double targetVy = std::clamp(errY * 0.28, -4.5, 4.5);
                m_player1->m_yVelocity = m_player1->m_yVelocity * (1.0 - 0.14 * strength) + targetVy * (0.14 * strength);
            }
            float rot = m_player1->getRotation();
            m_player1->setRotation(rot * static_cast<float>(1.0 - (0.15 * strength)));
        }
    }
};

class $modify(AetherPlayLayerHook, PlayLayer) {
    void resetLevel() {
        g_state.queuedJumpTicks = 0;
        g_state.coyoteTicks = 0;
        g_state.jumpedSinceGrounded = false;
        g_state.orbCooldown = 0;
        PlayLayer::resetLevel();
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
