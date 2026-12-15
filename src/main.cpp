#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <algorithm>
#include <cmath>
#include <deque>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace {

struct ModConfig {
    bool enabled = true;
    int bufferTicks = 12;          // 0..40 ticks a 240 TPS
    bool orbAssist = true;
    bool straightFly = true;
    float straightStrength = 0.65f; // 0.0..1.0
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
    int savedClicksCount = 0;
    std::deque<std::string> recentLogs;
};

RuntimeState g_state;

void pushLog(std::string const& msg) {
    g_state.recentLogs.push_front(msg);
    if (g_state.recentLogs.size() > 7) {
        g_state.recentLogs.pop_back();
    }
}

void saveConfig() {
    auto* mod = Mod::get();
    mod->setSavedValue("enabled", g_state.cfg.enabled);
    mod->setSavedValue("buffer-ticks", g_state.cfg.bufferTicks);
    mod->setSavedValue("orb-assist", g_state.cfg.orbAssist);
    mod->setSavedValue("straight-fly", g_state.cfg.straightFly);
    mod->setSavedValue("straight-strength", static_cast<double>(g_state.cfg.straightStrength));
    mod->setSavedValue("pause-on-menu", g_state.cfg.pauseOnMenu);
}

void loadConfig() {
    auto* mod = Mod::get();
    g_state.cfg.enabled = mod->getSavedValue<bool>("enabled", true);
    g_state.cfg.bufferTicks = std::clamp<int>(mod->getSavedValue<int64_t>("buffer-ticks", 12), 0, 40);
    g_state.cfg.orbAssist = mod->getSavedValue<bool>("orb-assist", true);
    g_state.cfg.straightFly = mod->getSavedValue<bool>("straight-fly", true);
    g_state.cfg.straightStrength = std::clamp<float>(
        static_cast<float>(mod->getSavedValue<double>("straight-strength", 0.65)),
        0.0f, 1.0f
    );
    g_state.cfg.pauseOnMenu = mod->getSavedValue<bool>("pause-on-menu", true);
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

// ============================================================================
// HUD DE NOTIFICACION INSTANTANEA (TECLA C)
// ============================================================================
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

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        float w = 220.f;
        float h = 34.f;
        this->setContentSize({w, h});
        this->setAnchorPoint({0.5f, 0.5f});
        this->setPosition({winSize.width / 2.f, winSize.height - 28.f});

        auto accent = active ? getAccentColor() : ccColor3B{235, 64, 82};
        auto surface = getSurfaceColor();

        auto* bg = CCLayerColor::create({surface.r, surface.g, surface.b, 235}, w, h);
        this->addChild(bg);

        auto* border = CCDrawNode::create();
        CCPoint rect[4] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
        border->drawPolygon(rect, 4, {0, 0, 0, 0}, 1.5f, ccc4FFromccc3B(accent));
        this->addChild(border, 2);

        auto* indicator = CCLayerColor::create({accent.r, accent.g, accent.b, 255}, 5.f, h);
        this->addChild(indicator, 3);

        auto* label = CCLabelBMFont::create(title.c_str(), "bigFont.fnt");
        label->setScale(0.38f);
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
    if (auto* scene = CCDirector::sharedDirector()->getRunningScene()) {
        if (auto* old = scene->getChildByID("aetherpulse-toast"_spr)) {
            old->removeFromParent();
        }
        auto* toast = ToastBanner::create(text, active);
        toast->setID("aetherpulse-toast"_spr);
        scene->addChild(toast, 9999);
    }
}

// ============================================================================
// PANEL FLOTANTE PERSONALIZABLE (TECLA MAYUS / SHIFT)
// ============================================================================
class AetherOverlay : public CCLayer {
protected:
    CCNode* m_container = nullptr;
    CCMenu* m_menu = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    CCLabelBMFont* m_ticksLabel = nullptr;
    CCLabelBMFont* m_straightLabel = nullptr;
    CCLabelBMFont* m_orbLabel = nullptr;
    CCLabelBMFont* m_statsLabel = nullptr;
    CCLabelBMFont* m_logLabel = nullptr;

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
        this->setKeypadEnabled(true);
        this->rebuildUI();
        return true;
    }

    void registerWithTouchDispatcher() override {
        CCDirector::sharedDirector()->getTouchDispatcher()->addTargetedDelegate(this, -510, true);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!g_state.menuOpen || !m_container) return false;
        auto local = m_container->convertToNodeSpace(touch->getLocation());
        auto size = m_container->getContentSize();
        // Si toca fuera del panel, cierra el menu
        if (local.x < 0 || local.y < 0 || local.x > size.width || local.y > size.height) {
            toggleMenu(false);
        }
        return true;
    }

    void keyBackClicked() override {
        if (g_state.menuOpen) toggleMenu(false);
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
            } else {
                if (g_state.cfg.pauseOnMenu && !g_state.wasPausedBeforeMenu) {
                    if (auto* pauseLayer = CCDirector::sharedDirector()->getRunningScene()->getChildByType<PauseLayer>(0)) {
                        pauseLayer->onResume(nullptr);
                    }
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
        lbl->setScale(0.34f);
        lbl->setPosition({size.width / 2.f, size.height / 2.f});
        lbl->setColor({245, 242, 255});
        node->addChild(lbl, 3);

        auto* btn = CCMenuItemSpriteExtra::create(node, this, callback);
        btn->m_scaleMultiplier = 1.04f;
        return btn;
    }

    void rebuildUI() {
        this->removeAllChildren();

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        float panelW = 430.f;
        float panelH = 265.f;

        // Fondo tenue detras del panel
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

        // Cuerpo principal
        auto* card = CCLayerColor::create({surface.r, surface.g, surface.b, alpha}, panelW, panelH);
        m_container->addChild(card, 0);

        // Barra superior estilo Arcade
        auto* header = CCLayerColor::create({
            static_cast<GLubyte>(std::min(255, surface.r + 16)),
            static_cast<GLubyte>(std::min(255, surface.g + 12)),
            static_cast<GLubyte>(std::min(255, surface.b + 26)),
            255
        }, panelW, 36.f);
        header->setPosition({0.f, panelH - 36.f});
        m_container->addChild(header, 1);

        // Borde neon exterior + linea divisoria
        auto* frame = CCDrawNode::create();
        CCPoint box[4] = {{0, 0}, {panelW, 0}, {panelW, panelH}, {0, panelH}};
        frame->drawPolygon(box, 4, {0, 0, 0, 0}, 2.0f, ccc4FFromccc3B(accent));
        frame->drawSegment({0.f, panelH - 36.f}, {panelW, panelH - 36.f}, 1.2f, ccc4FFromccc3B(accent));
        m_container->addChild(frame, 3);

        // Titulo e indicador de teclas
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

        // Boton Cerrar (X)
        auto* closeBtn = makePillButton("X", {26.f, 24.f}, {45, 18, 28}, {235, 64, 82}, menu_selector(AetherOverlay::onClose));
        closeBtn->setPosition({panelW - 20.f, panelH - 18.f});
        m_menu->addChild(closeBtn);

        // Fila 1: Estado Principal (ON / OFF)
        ccColor3B stateFill = g_state.cfg.enabled
            ? ccColor3B{static_cast<GLubyte>(accent.r / 3), static_cast<GLubyte>(accent.g / 3), static_cast<GLubyte>(accent.b / 3)}
            : ccColor3B{40, 20, 26};
        ccColor3B stateBorder = g_state.cfg.enabled ? accent : ccColor3B{235, 64, 82};

        auto* toggleBtn = makePillButton(
            g_state.cfg.enabled ? "SISTEMA: ACTIVADO (TECLA C)" : "SISTEMA: DESACTIVADO (TECLA C)",
            {panelW - 28.f, 28.f},
            stateFill,
            stateBorder,
            menu_selector(AetherOverlay::onToggleSystem)
        );
        toggleBtn->setPosition({panelW / 2.f, panelH - 58.f});
        m_menu->addChild(toggleBtn);

        // Fila 2: Prediccion de Input (Ticks a 240 TPS)
        float row2Y = panelH - 96.f;
        std::string tickTxt = fmt::format("PREDICCION: {} TICKS ({:.1f}f @60)", g_state.cfg.bufferTicks, g_state.cfg.bufferTicks / 4.0f);
        m_ticksLabel = CCLabelBMFont::create(tickTxt.c_str(), "bigFont.fnt");
        m_ticksLabel->setScale(0.34f);
        m_ticksLabel->setAnchorPoint({0.f, 0.5f});
        m_ticksLabel->setPosition({16.f, row2Y});
        m_container->addChild(m_ticksLabel, 4);

        auto* minus4 = makePillButton("-4", {32.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksMinus4));
        minus4->setPosition({panelW - 122.f, row2Y});
        m_menu->addChild(minus4);

        auto* minus1 = makePillButton("-1", {28.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksMinus1));
        minus1->setPosition({panelW - 88.f, row2Y});
        m_menu->addChild(minus1);

        auto* plus1 = makePillButton("+1", {28.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksPlus1));
        plus1->setPosition({panelW - 56.f, row2Y});
        m_menu->addChild(plus1);

        auto* plus4 = makePillButton("+4", {32.f, 22.f}, {26, 22, 38}, accent, menu_selector(AetherOverlay::onTicksPlus4));
        plus4->setPosition({panelW - 22.f, row2Y});
        m_menu->addChild(plus4);

        // Fila 3: Straight-Fly & Orb Safe-Timing
        float row3Y = panelH - 130.f;
        auto* straightBtn = makePillButton(
            g_state.cfg.straightFly
                ? fmt::format("STRAIGHT-FLY: ON ({}%)", static_cast<int>(g_state.cfg.straightStrength * 100))
                : "STRAIGHT-FLY: OFF",
            {194.f, 24.f},
            g_state.cfg.straightFly ? ccColor3B{28, 22, 46} : ccColor3B{25, 22, 32},
            g_state.cfg.straightFly ? accent : ccColor3B{90, 90, 110},
            menu_selector(AetherOverlay::onToggleStraight)
        );
        straightBtn->setPosition({111.f, row3Y});
        m_menu->addChild(straightBtn);

        auto* orbBtn = makePillButton(
            g_state.cfg.orbAssist ? "ORB TIMING: ON" : "ORB TIMING: OFF",
            {194.f, 24.f},
            g_state.cfg.orbAssist ? ccColor3B{28, 22, 46} : ccColor3B{25, 22, 32},
            g_state.cfg.orbAssist ? accent : ccColor3B{90, 90, 110},
            menu_selector(AetherOverlay::onToggleOrb)
        );
        orbBtn->setPosition({panelW - 111.f, row3Y});
        m_menu->addChild(orbBtn);

        // Fila 4: Temas Rapidos (Personalizacion instantanea sin salir del nivel)
        float row4Y = panelH - 164.f;
        auto* themeTitle = CCLabelBMFont::create("TEMA:", "bigFont.fnt");
        themeTitle->setScale(0.32f);
        themeTitle->setAnchorPoint({0.f, 0.5f});
        themeTitle->setPosition({16.f, row4Y});
        m_container->addChild(themeTitle, 4);

        auto* tViolet = makePillButton("VIOLETA", {76.f, 22.f}, {38, 18, 58}, {157, 78, 221}, menu_selector(AetherOverlay::onThemeViolet));
        tViolet->setPosition({106.f, row4Y});
        m_menu->addChild(tViolet);

        auto* tCrimson = makePillButton("CARMESI", {76.f, 22.f}, {54, 16, 26}, {239, 35, 60}, menu_selector(AetherOverlay::onThemeCrimson));
        tCrimson->setPosition({188.f, row4Y});
        m_menu->addChild(tCrimson);

        auto* tCyan = makePillButton("CIAN", {76.f, 22.f}, {14, 42, 54}, {0, 212, 255}, menu_selector(AetherOverlay::onThemeCyan));
        tCyan->setPosition({270.f, row4Y});
        m_menu->addChild(tCyan);

        auto* tEmerald = makePillButton("ESMERALDA", {86.f, 22.f}, {14, 48, 34}, {16, 185, 129}, menu_selector(AetherOverlay::onThemeEmerald));
        tEmerald->setPosition({358.f, row4Y});
        m_menu->addChild(tEmerald);

        // Caja inferior: Telemetria y Log en vivo
        auto* logBox = CCLayerColor::create({8, 7, 14, 210}, panelW - 28.f, 68.f);
        logBox->setPosition({14.f, 12.f});
        m_container->addChild(logBox, 1);

        std::string stats = fmt::format("CLICS SALVADOS EN SESION: {}   |   240 TPS ENGINE", g_state.savedClicksCount);
        m_statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        m_statsLabel->setScale(0.32f);
        m_statsLabel->setAnchorPoint({0.f, 0.5f});
        m_statsLabel->setPosition({20.f, 68.f});
        m_container->addChild(m_statsLabel, 4);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(3, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Listo. Usa [Mayus] para abrir/cerrar y [C] para alternar.\n";
        }

        m_logLabel = CCLabelBMFont::create(combinedLog.c_str(), "chatFont.fnt");
        m_logLabel->setScale(0.45f);
        m_logLabel->setAnchorPoint({0.f, 1.f});
        m_logLabel->setPosition({20.f, 56.f});
        m_logLabel->setColor({215, 210, 235});
        m_container->addChild(m_logLabel, 4);
    }

    void onClose(CCObject*) { toggleMenu(false); }

    void onToggleSystem(CCObject*) {
        g_state.cfg.enabled = !g_state.cfg.enabled;
        saveConfig();
        pushLog(g_state.cfg.enabled ? "Motor predictivo ACTIVADO" : "Motor predictivo DESACTIVADO");
        rebuildUI();
    }

    void adjustTicks(int delta) {
        g_state.cfg.bufferTicks = std::clamp(g_state.cfg.bufferTicks + delta, 0, 40);
        saveConfig();
        pushLog(fmt::format("Buffer ajustado a {} ticks", g_state.cfg.bufferTicks));
        rebuildUI();
    }

    void onTicksMinus4(CCObject*) { adjustTicks(-4); }
    void onTicksMinus1(CCObject*) { adjustTicks(-1); }
    void onTicksPlus1(CCObject*) { adjustTicks(1); }
    void onTicksPlus4(CCObject*) { adjustTicks(4); }

    void onToggleStraight(CCObject*) {
        g_state.cfg.straightFly = !g_state.cfg.straightFly;
        saveConfig();
        pushLog(g_state.cfg.straightFly ? "Straight-Fly activado" : "Straight-Fly desactivado");
        rebuildUI();
    }

    void onToggleOrb(CCObject*) {
        g_state.cfg.orbAssist = !g_state.cfg.orbAssist;
        saveConfig();
        pushLog(g_state.cfg.orbAssist ? "Orb Safe-Timing activado" : "Orb Safe-Timing desactivado");
        rebuildUI();
    }

    void applyTheme(ccColor3B accent, ccColor3B surface, std::string const& name) {
        Mod::get()->setSettingValue("accent-color", accent);
        Mod::get()->setSettingValue("surface-color", surface);
        pushLog("Tema cambiado a " + name);
        rebuildUI();
    }

    void onThemeViolet(CCObject*) { applyTheme({157, 78, 221}, {15, 12, 24}, "Violeta Neon"); }
    void onThemeCrimson(CCObject*) { applyTheme({239, 35, 60}, {22, 10, 15}, "Carmesi Arcade"); }
    void onThemeCyan(CCObject*) { applyTheme({0, 212, 255}, {10, 18, 26}, "Cian Electrico"); }
    void onThemeEmerald(CCObject*) { applyTheme({16, 185, 129}, {10, 22, 18}, "Esmeralda"); }
};

AetherOverlay* getOrAttachOverlay() {
    auto* scene = CCDirector::sharedDirector()->getRunningScene();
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

// ============================================================================
// LOGICA DE PREDICCION Y STRAIGHT-FLY EN PLAYLAYER
// ============================================================================
bool wouldCollideSoon(PlayLayer* pl, PlayerObject* player, int lookaheadTicks) {
    if (!pl || !player || !pl->m_objects) return false;

    auto pos = player->getPosition();
    float speedX = static_cast<float>(player->m_playerSpeed) * 10.38f;
    float velY = static_cast<float>(player->m_yVelocity);
    float dt = 1.0f / 240.0f;

    // Proyeccion cinematica rapida sobre los proximos ticks sin tocar el nivel real
    for (int t = 1; t <= lookaheadTicks; ++t) {
        float simX = pos.x + speedX * (dt * t * 60.0f);
        float simY = pos.y + velY * (dt * t * 60.0f);

        CCObject* obj = nullptr;
        CCARRAY_FOREACH(pl->m_objects, obj) {
            auto* gObj = typeinfo_cast<GameObject*>(obj);
            if (!gObj || gObj->m_isGroupDisabled) continue;

            // Solo evalua peligros (Hazard = 2) cercanos en el eje X
            if (gObj->m_objectType == GameObjectType::Hazard) {
                auto oPos = gObj->getPosition();
                if (std::abs(oPos.x - simX) < 13.5f && std::abs(oPos.y - simY) < 13.5f) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

// ============================================================================
// HOOKS DE GEOMETRY DASH 2.2091
// ============================================================================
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

        // Si el clic inmediato provoca impacto en los primeros 2 ticks pero retrasarlo salva al jugador,
        // retenemos el clic hasta el tick seguro dentro del presupuesto configurado.
        if (g_state.cfg.bufferTicks > 0 && wouldCollideSoon(pl, this, 2)) {
            g_state.pendingPress = true;
            g_state.delayedPressTicks = std::min(g_state.cfg.bufferTicks, 8);
            g_state.savedClicksCount++;
            pushLog(fmt::format("Clic prematuro retenido (+{}t)", g_state.delayedPressTicks));
            return;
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

        // Ejecutar clic retenido cuando llega el tick seguro
        if (g_state.pendingPress) {
            g_state.delayedPressTicks--;
            if (g_state.delayedPressTicks <= 0 || !wouldCollideSoon(this, m_player1, 2)) {
                g_state.pendingPress = false;
                if (g_state.holdingP1) {
                    g_state.isSimulating = true;
                    m_player1->pushButton(PlayerButton::Jump);
                    g_state.isSimulating = false;
                }
            }
        }

        // Asistencia suave de Straight-Fly para Nave y Wave
        if (g_state.cfg.straightFly && (m_player1->m_isShip || m_player1->m_isDart)) {
            double vy = m_player1->m_yVelocity;
            double damping = 1.0 - (0.045 * g_state.cfg.straightStrength);
            if (std::abs(vy) > 0.25) {
                m_player1->m_yVelocity = vy * damping;
            }
        }
    }
};

// Boton de acceso rapido tambien en el menu de pausa (util para movil o raton)
class $modify(AetherPauseHook, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();

        auto* spr = CCSprite::createWithSpriteFrameName("GJ_optionsBtn_001.png");
        if (!spr) return;
        spr->setScale(0.65f);
        spr->setColor(getAccentColor());

        auto* btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(AetherPauseHook::onOpenAether));
        if (auto* leftMenu = this->getChildByID("left-button-menu")) {
            leftMenu->addChild(btn);
            leftMenu->updateLayout();
        }
    }

    void onOpenAether(CCObject*) {
        if (auto* overlay = getOrAttachOverlay()) {
            overlay->toggleMenu(true);
        }
    }
};

class $modify(AetherDirectorHook, CCDirector) {
    void willSwitchToScene(CCScene* scene) {
        CCDirector::willSwitchToScene(scene);
        if (!scene) return;

        Loader::get()->queueInMainThread([scene = Ref(scene)]() {
            if (CCDirector::sharedDirector()->getRunningScene() != scene) return;
            if (!scene->getChildByID("aetherpulse-overlay"_spr)) {
                auto* overlay = AetherOverlay::create();
                overlay->setID("aetherpulse-overlay"_spr);
                overlay->setVisible(g_state.menuOpen);
                scene->addChild(overlay, 9000);
            }
        });
    }
};

// ============================================================================
// REGISTRO DE ATAJOS DE TECLADO (MAYUS / SHIFT Y C)
// ============================================================================
$on_mod(Loaded) {
    loadConfig();
    pushLog("AetherPulse cargado para GD 2.2091");

    // Tecla Mayus (Shift): Abre o cierra el panel flotante en pantalla
    listenForKeybindSettingPresses("keybind-menu", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat) return;
        if (auto* overlay = getOrAttachOverlay()) {
            overlay->toggleMenu(!g_state.menuOpen);
        }
    });

    // Tecla C: Activa o desactiva el mod instantaneamente
    listenForKeybindSettingPresses("keybind-toggle", [](Keybind const&, bool down, bool repeat, double) {
        if (!down || repeat) return;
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
    });
}
