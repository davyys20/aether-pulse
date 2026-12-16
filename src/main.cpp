#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <string>

using namespace geode::prelude;

namespace {

constexpr int kGridCells = 10;

struct ModConfig {
    bool enabled = true;
    int tpsWindow = 32;          // 0 a 80 TPS reales
    bool waveAssist = true;
    bool cubeAssist = true;
    bool trainMode = false;
    int trainSpeedPct = 50;      // 25% a 100%
    bool gridVisible = true;     // Mostrar/ocultar cuadrícula en pantalla
    bool gridActive = true;      // Activar/desactivar lógica de cuadrícula/aviso
    bool soundTin = true;        // Sonido "tin" al corregir/salvar
    int trainPhase = 1;          // 1 a 10
    bool pauseOnMenu = true;
};

struct RuntimeState {
    ModConfig cfg;
    bool menuOpen = false;
    bool isSimulating = false;
    bool holdingJump = false;

    bool holdingDelayedWaveUp = false;
    int delayedWaveTicksLeft = 0;
    int delayedWaveMaxTicks = 0;

    int queuedCubeJumpTicks = 0;
    int initialCubeQueuedTicks = 0;
    int coyoteTicks = 0;
    bool jumpedSinceGrounded = false;

    int correctedCount = 0;
    int canceledCount = 0;
    int phaseSaves = 0;
    std::array<bool, kGridCells> cellGreen{};
    int nextCellIndex = 0;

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
    mod->setSavedValue("tps-window", g_state.cfg.tpsWindow);
    mod->setSavedValue("wave-assist", g_state.cfg.waveAssist);
    mod->setSavedValue("cube-assist", g_state.cfg.cubeAssist);
    mod->setSavedValue("train-mode", g_state.cfg.trainMode);
    mod->setSavedValue("train-speed", g_state.cfg.trainSpeedPct);
    mod->setSavedValue("grid-visible", g_state.cfg.gridVisible);
    mod->setSavedValue("grid-active", g_state.cfg.gridActive);
    mod->setSavedValue("sound-tin", g_state.cfg.soundTin);
    mod->setSavedValue("train-phase", g_state.cfg.trainPhase);
}

void loadConfig() {
    auto* mod = Mod::get();
    g_state.cfg.enabled = mod->getSavedValue<bool>("enabled", true);
    g_state.cfg.tpsWindow = std::clamp<int>(mod->getSavedValue<int64_t>("tps-window", 32), 0, 80);
    g_state.cfg.waveAssist = mod->getSavedValue<bool>("wave-assist", true);
    g_state.cfg.cubeAssist = mod->getSavedValue<bool>("cube-assist", true);
    g_state.cfg.trainMode = mod->getSavedValue<bool>("train-mode", false);
    g_state.cfg.trainSpeedPct = std::clamp<int>(mod->getSavedValue<int64_t>("train-speed", 50), 25, 100);
    g_state.cfg.gridVisible = mod->getSavedValue<bool>("grid-visible", true);
    g_state.cfg.gridActive = mod->getSavedValue<bool>("grid-active", true);
    g_state.cfg.soundTin = mod->getSavedValue<bool>("sound-tin", true);
    g_state.cfg.trainPhase = std::clamp<int>(mod->getSavedValue<int64_t>("train-phase", 1), 1, 10);
}

std::string getPhaseInstruction(int phase) {
    switch (phase) {
        case 1: return "F1/10 (50% vel): Wave cerca de techo/rampa, clic temprano";
        case 2: return "F2/10 (50% vel): Wave esquiva arriba/abajo rozando";
        case 3: return "F3/10 (50% vel): Wave suelta rapido clic retenido";
        case 4: return "F4/10 (75% vel): Wave pasillo estrecho sin micro-clics";
        case 5: return "F5/10 (75% vel): Wave cambios de direccion seguidos";
        case 6: return "F6/10 (75% vel): Wave ajuste fino cerca de pinchos";
        case 7: return "F7/10 (75% vel): Cubo (Q) clic antes de aterrizar";
        case 8: return "F8/10 (75% vel): Cubo (Q) clic justo al salir del borde";
        case 9: return "F9/10 (100% vel): Wave real sin camara lenta";
        case 10: return "F10/10 (100% vel): Cubo (Q) real + calibracion final";
        default: return "Entreno listo";
    }
}

void playTinSound() {
    if (!g_state.cfg.soundTin) return;
    if (auto* engine = FMODAudioEngine::sharedEngine()) {
        // Sonido corto del juego ("tin" / click limpio); si no existe en tu build, FMOD lo ignora sin crashear
        engine->playEffect("achievement_01.ogg", 1.35f, 0.0f, 0.35f);
    }
}

void recordSaveEvent(std::string const& reason, bool isCancel = false) {
    if (isCancel) {
        g_state.canceledCount++;
    } else {
        g_state.correctedCount++;
        g_state.phaseSaves++;
    }

    if (g_state.cfg.gridActive && !isCancel) {
        int idx = g_state.nextCellIndex % kGridCells;
        g_state.cellGreen[idx] = true;
        g_state.nextCellIndex = (g_state.nextCellIndex + 1) % kGridCells;
        playTinSound();
    }

    // Avance automatico de fase en modo entrenamiento cada 2 salvadas en la fase actual
    if (g_state.cfg.trainMode && !isCancel && g_state.phaseSaves >= 2) {
        g_state.phaseSaves = 0;
        if (g_state.cfg.trainPhase < 10) {
            g_state.cfg.trainPhase++;
            // Ajusta suavemente la ventana TPS segun la fase
            if (g_state.cfg.trainPhase <= 3) g_state.cfg.tpsWindow = 40;
            else if (g_state.cfg.trainPhase <= 6) g_state.cfg.tpsWindow = 28;
            else if (g_state.cfg.trainPhase <= 8) g_state.cfg.tpsWindow = 22;
            else g_state.cfg.tpsWindow = 18;
            saveConfig();
            pushLog(fmt::format("Avanza a Fase {}/10 (TPS: {})", g_state.cfg.trainPhase, g_state.cfg.tpsWindow));
        }
    }

    pushLog(fmt::format("#{} {}", isCancel ? g_state.canceledCount : g_state.correctedCount, reason));
}

class GridHudNode : public CCNode {
public:
    static GridHudNode* create() {
        auto* ret = new GridHudNode();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }

    bool init() override {
        if (!CCNode::init()) return false;
        this->scheduleUpdate();
        return true;
    }

    void update(float) override {
        this->removeAllChildren();
        if (!g_state.cfg.enabled || !g_state.cfg.gridVisible) return;

        auto winSize = CCDirector::get()->getWinSize();
        float cellSize = 10.f;
        float gap = 3.f;
        float totalW = kGridCells * cellSize + (kGridCells - 1) * gap + 8.f;
        float totalH = cellSize + 8.f;

        float x0 = winSize.width - totalW - 12.f;
        float y0 = winSize.height - totalH - 12.f;

        GLubyte alpha = static_cast<GLubyte>(g_state.cfg.gridActive ? 190 : 110);
        auto* bg = CCLayerColor::create({12, 10, 20, alpha}, totalW, totalH);
        this->addChild(bg, 0);

        auto* draw = CCDrawNode::create();
        for (int i = 0; i < kGridCells; ++i) {
            float cx = x0 + 4.f + i * (cellSize + gap);
            float cy = y0 + 4.f;
            ccColor4F col = !g_state.cfg.gridActive
                ? ccColor4F{0.35f, 0.35f, 0.42f, 0.8f}
                : (g_state.cellGreen[i]
                    ? ccColor4F{0.18f, 0.85f, 0.45f, 0.95f}
                    : ccColor4F{0.92f, 0.25f, 0.32f, 0.90f});

            CCPoint pts[4] = {
                {cx, cy},
                {cx + cellSize, cy},
                {cx + cellSize, cy + cellSize},
                {cx, cy + cellSize}
            };
            draw->drawPolygon(pts, 4, col, 0.8f, {1.f, 1.f, 1.f, 0.25f});
        }
        this->addChild(draw, 1);
    }
};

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
        float w = 190.f;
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
        lbl->setScale(0.26f);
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
        float panelW = 324.f;
        float panelH = 268.f;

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

        auto* title = CCLabelBMFont::create("AETHERPULSE WAVE/Q [A]", "bigFont.fnt");
        title->setScale(0.30f);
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

        // FILA 1: ACTIVO / APAGADO [C]
        ccColor3B stateFill = g_state.cfg.enabled ? ccColor3B{42, 22, 64} : ccColor3B{44, 18, 24};
        ccColor3B stateBorder = g_state.cfg.enabled ? accent : ccColor3B{235, 64, 82};

        auto* toggleBtn = makeBtn(
            g_state.cfg.enabled ? "ACTIVO [C]" : "APAGADO [C]",
            {panelW - 20.f, 19.f},
            stateFill,
            stateBorder,
            menu_selector(AetherOverlay::onToggleSystem)
        );
        toggleBtn->setPosition({panelW / 2.f, panelH - 40.f});
        m_menu->addChild(toggleBtn);

        // FILA 2: RANGO EN TPS REALES (0 - 80 TPS)
        float row2Y = panelH - 65.f;
        float msWin = (g_state.cfg.tpsWindow / 240.0f) * 1000.0f;
        std::string tpsTxt = fmt::format("RANGO: {} TPS ({:.0f}ms)", g_state.cfg.tpsWindow, msWin);
        auto* tpsLabel = CCLabelBMFont::create(tpsTxt.c_str(), "bigFont.fnt");
        tpsLabel->setScale(0.26f);
        tpsLabel->setAnchorPoint({0.f, 0.5f});
        tpsLabel->setPosition({10.f, row2Y});
        m_container->addChild(tpsLabel, 4);

        auto* minus8 = makeBtn("-8", {26.f, 17.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTpsMinus8));
        minus8->setPosition({panelW - 104.f, row2Y});
        m_menu->addChild(minus8);

        auto* minus1 = makeBtn("-1", {24.f, 17.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTpsMinus1));
        minus1->setPosition({panelW - 76.f, row2Y});
        m_menu->addChild(minus1);

        auto* plus1 = makeBtn("+1", {24.f, 17.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTpsPlus1));
        plus1->setPosition({panelW - 50.f, row2Y});
        m_menu->addChild(plus1);

        auto* plus8 = makeBtn("+8", {26.f, 17.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onTpsPlus8));
        plus8->setPosition({panelW - 22.f, row2Y});
        m_menu->addChild(plus8);

        // FILA 3: CUADRICULA (VER/OCULTAR + ON/OFF) Y SONIDO TIN
        float row3Y = panelH - 89.f;
        auto* gridVisBtn = makeBtn(
            g_state.cfg.gridVisible ? "CUADRICULA: VER" : "CUADRICULA: OCULTA",
            {112.f, 18.f},
            g_state.cfg.gridVisible ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.gridVisible ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleGridVisible)
        );
        gridVisBtn->setPosition({66.f, row3Y});
        m_menu->addChild(gridVisBtn);

        auto* gridActBtn = makeBtn(
            g_state.cfg.gridActive ? "VERDE/ROJO: ON" : "VERDE/ROJO: OFF",
            {106.f, 18.f},
            g_state.cfg.gridActive ? ccColor3B{22, 52, 36} : ccColor3B{44, 18, 24},
            g_state.cfg.gridActive ? ccColor3B{46, 213, 115} : ccColor3B{235, 64, 82},
            menu_selector(AetherOverlay::onToggleGridActive)
        );
        gridActBtn->setPosition({182.f, row3Y});
        m_menu->addChild(gridActBtn);

        auto* tinBtn = makeBtn(
            g_state.cfg.soundTin ? "TIN: ON" : "TIN: OFF",
            {76.f, 18.f},
            g_state.cfg.soundTin ? ccColor3B{28, 22, 46} : ccColor3B{24, 21, 30},
            g_state.cfg.soundTin ? accent : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleTin)
        );
        tinBtn->setPosition({panelW - 48.f, row3Y});
        m_menu->addChild(tinBtn);

        // FILA 4: ENTRENO POR 10 FASES + WAVE/CUBO
        float row4Y = panelH - 113.f;
        auto* trainBtn = makeBtn(
            g_state.cfg.trainMode ? fmt::format("ENTRENO F{}/10 ({}%)", g_state.cfg.trainPhase, g_state.cfg.trainSpeedPct) : "ENTRENO: OFF",
            {148.f, 18.f},
            g_state.cfg.trainMode ? ccColor3B{54, 24, 78} : ccColor3B{24, 21, 30},
            g_state.cfg.trainMode ? ccColor3B{200, 120, 255} : ccColor3B{85, 85, 105},
            menu_selector(AetherOverlay::onToggleTrain)
        );
        trainBtn->setPosition({84.f, row4Y});
        m_menu->addChild(trainBtn);

        auto* phasePrev = makeBtn("<F", {34.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onPhasePrev));
        phasePrev->setPosition({178.f, row4Y});
        m_menu->addChild(phasePrev);

        auto* phaseNext = makeBtn("F>", {34.f, 18.f}, {24, 20, 36}, accent, menu_selector(AetherOverlay::onPhaseNext));
        phaseNext->setPosition({215.f, row4Y});
        m_menu->addChild(phaseNext);

        auto* resetGridBtn = makeBtn("RESET", {64.f, 18.f}, {28, 20, 36}, accent, menu_selector(AetherOverlay::onResetGrid));
        resetGridBtn->setPosition({panelW - 42.f, row4Y});
        m_menu->addChild(resetGridBtn);

        // FILA 5: CONSOLA Y MISION DE FASE ACTUAL
        auto* logBox = CCLayerColor::create({8, 7, 14, 215}, panelW - 20.f, 130.f);
        logBox->setPosition({10.f, 8.f});
        m_container->addChild(logBox, 1);

        std::string stats = fmt::format("SALVADAS: {} | CANCEL: {}", g_state.correctedCount, g_state.canceledCount);
        auto* statsLabel = CCLabelBMFont::create(stats.c_str(), "goldFont.fnt");
        statsLabel->setScale(0.26f);
        statsLabel->setAnchorPoint({0.f, 0.5f});
        statsLabel->setPosition({15.f, 127.f});
        m_container->addChild(statsLabel, 4);

        auto* clearBtn = makeBtn("LIMPIAR", {54.f, 15.f}, {28, 20, 36}, accent, menu_selector(AetherOverlay::onClearLogs));
        clearBtn->setPosition({panelW - 42.f, 127.f});
        m_menu->addChild(clearBtn);

        std::string mission = getPhaseInstruction(g_state.cfg.trainPhase);
        auto* missionLabel = CCLabelBMFont::create(mission.c_str(), "chatFont.fnt");
        missionLabel->setScale(0.35f);
        missionLabel->setAnchorPoint({0.f, 0.5f});
        missionLabel->setPosition({15.f, 111.f});
        missionLabel->setColor({170, 240, 195});
        m_container->addChild(missionLabel, 4);

        std::string combinedLog;
        for (size_t i = 0; i < std::min<size_t>(5, g_state.recentLogs.size()); ++i) {
            combinedLog += "> " + g_state.recentLogs[i] + "\n";
        }
        if (combinedLog.empty()) {
            combinedLog = "> Puntos rojos pasan a verde al salvar + tin.\n";
        }

        auto* logLabel = CCLabelBMFont::create(combinedLog.c_str(), "chatFont.fnt");
        logLabel->setScale(0.35f);
        logLabel->setAnchorPoint({0.f, 1.f});
        logLabel->setPosition({15.f, 100.f});
        logLabel->setColor({215, 210, 235});
        m_container->addChild(logLabel, 4);
    }

    void onClose(CCObject*) { toggleMenu(false); }

    void onToggleSystem(CCObject*) {
        g_state.cfg.enabled = !g_state.cfg.enabled;
        saveConfig();
        rebuildUI();
    }

    void adjustTps(int delta) {
        g_state.cfg.tpsWindow = std::clamp(g_state.cfg.tpsWindow + delta, 0, 80);
        saveConfig();
        rebuildUI();
    }

    void onTpsMinus8(CCObject*) { adjustTps(-8); }
    void onTpsMinus1(CCObject*) { adjustTps(-1); }
    void onTpsPlus1(CCObject*) { adjustTps(1); }
    void onTpsPlus8(CCObject*) { adjustTps(8); }

    void onToggleGridVisible(CCObject*) {
        g_state.cfg.gridVisible = !g_state.cfg.gridVisible;
        saveConfig();
        rebuildUI();
    }

    void onToggleGridActive(CCObject*) {
        g_state.cfg.gridActive = !g_state.cfg.gridActive;
        saveConfig();
        rebuildUI();
    }

    void onToggleTin(CCObject*) {
        g_state.cfg.soundTin = !g_state.cfg.soundTin;
        saveConfig();
        if (g_state.cfg.soundTin) playTinSound();
        rebuildUI();
    }

    void onToggleTrain(CCObject*) {
        g_state.cfg.trainMode = !g_state.cfg.trainMode;
        if (g_state.cfg.trainMode && g_state.cfg.trainPhase <= 3) g_state.cfg.trainSpeedPct = 50;
        else if (g_state.cfg.trainMode && g_state.cfg.trainPhase <= 8) g_state.cfg.trainSpeedPct = 75;
        else if (g_state.cfg.trainMode) g_state.cfg.trainSpeedPct = 100;
        saveConfig();
        rebuildUI();
    }

    void onPhasePrev(CCObject*) {
        g_state.cfg.trainPhase = std::max(1, g_state.cfg.trainPhase - 1);
        g_state.phaseSaves = 0;
        saveConfig();
        rebuildUI();
    }

    void onPhaseNext(CCObject*) {
        g_state.cfg.trainPhase = std::min(10, g_state.cfg.trainPhase + 1);
        g_state.phaseSaves = 0;
        saveConfig();
        rebuildUI();
    }

    void onResetGrid(CCObject*) {
        g_state.cellGreen.fill(false);
        g_state.nextCellIndex = 0;
        g_state.phaseSaves = 0;
        rebuildUI();
    }

    void onClearLogs(CCObject*) {
        g_state.recentLogs.clear();
        g_state.correctedCount = 0;
        g_state.canceledCount = 0;
        g_state.phaseSaves = 0;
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

bool isCubeMode(PlayerObject* p) {
    if (!p) return false;
    return !p->m_isShip && !p->m_isDart && !p->m_isBird && !p->m_isBall && !p->m_isRobot && !p->m_isSpider && !p->m_isSwing;
}

float getSpeedX(PlayerObject* p) {
    if (!p) return 10.38f;
    return (p->m_playerSpeed > 0.f) ? (static_cast<float>(p->m_playerSpeed) * 10.38f) : 10.38f;
}

bool hitsObstacleAt(GJBaseGameLayer* game, PlayerObject* player, float x, float y, bool checkSolids) {
    if (!game || !player) return false;

    float scale = player->m_vehicleSize > 0.f ? player->m_vehicleSize : 1.0f;
    float half = (player->m_isDart ? 3.5f : 6.8f) * scale;
    CCRect pRect = {x - half, y - half, half * 2.f, half * 2.f};

    auto checkObj = [&](GameObject* gObj) -> bool {
        if (!gObj || gObj->m_isGroupDisabled || gObj->m_isHide) return false;
        auto oPos = gObj->getPosition();
        if (std::abs(oPos.x - x) > 65.f || std::abs(oPos.y - y) > 65.f) return false;

        auto t = gObj->m_objectType;
        bool isHazard = (t == GameObjectType::Hazard);
        bool isSolid = checkSolids && (t == GameObjectType::Slope || t == GameObjectType::Solid);
        if (!isHazard && !isSolid) return false;

        CCRect hRect = gObj->getObjectRect();
        if (hRect.size.width <= 0.f || hRect.size.height <= 0.f) {
            hRect = {oPos.x - 8.f, oPos.y - 8.f, 16.f, 16.f};
        }
        return pRect.intersectsRect(hRect);
    };

    if (!game->m_sections.empty()) {
        int secIdx = std::max(0, static_cast<int>(x / 100.0f));
        int totalSecs = static_cast<int>(game->m_sections.size());
        for (int s = std::max(0, secIdx - 1); s <= std::min(totalSecs - 1, secIdx + 1); ++s) {
            auto* subVec = game->m_sections[s];
            if (!subVec) continue;
            for (auto* innerVec : *subVec) {
                if (!innerVec) continue;
                for (auto* gObj : *innerVec) {
                    if (checkObj(gObj)) return true;
                }
            }
        }
    } else if (game->m_objects) {
        for (auto* gObj : CCArrayExt<GameObject*>(game->m_objects)) {
            if (checkObj(gObj)) return true;
        }
    }
    return false;
}

bool wavePathHitsUp(GJBaseGameLayer* game, PlayerObject* player, int ticks, bool goingUp) {
    if (!game || !player || !player->m_isDart || ticks <= 0) return false;

    auto pos = player->getPosition();
    float gravDir = player->m_isUpsideDown ? -1.0f : 1.0f;
    float speedX = getSpeedX(player);
    float slopeFactor = (player->m_vehicleSize < 0.8f) ? 2.0f : 1.0f;
    float velY = speedX * slopeFactor * (goingUp ? 1.0f : -1.0f) * gravDir;
    float step = 1.0f / 240.0f;

    float simX = pos.x;
    float simY = pos.y;
    for (int t = 1; t <= ticks; ++t) {
        simX += speedX * (step * 60.0f);
        simY += velY * (step * 60.0f);
        if (hitsObstacleAt(game, player, simX, simY, true)) {
            return true;
        }
    }
    return false;
}

bool cubeJumpHitsHazard(GJBaseGameLayer* game, PlayerObject* player, int ticks, bool jumpNow) {
    if (!game || !player || ticks <= 0) return false;

    auto pos = player->getPosition();
    float gravDir = player->m_isUpsideDown ? -1.0f : 1.0f;
    float speedX = getSpeedX(player);
    float velY = jumpNow ? (11.18f * gravDir) : static_cast<float>(player->m_yVelocity);
    float gravity = -0.958f * gravDir;
    float step = 1.0f / 240.0f;

    float simX = pos.x;
    float simY = pos.y;
    for (int t = 1; t <= ticks; ++t) {
        simX += speedX * (step * 60.0f);
        velY += gravity * (step * 60.0f);
        simY += velY * (step * 60.0f);
        if (hitsObstacleAt(game, player, simX, simY, false)) {
            return true;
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

class $modify(AetherGameHook, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        if (!g_state.cfg.enabled || g_state.isSimulating || !isPlayer1 || button != 1 || !m_player1) {
            GJBaseGameLayer::handleButton(down, button, isPlayer1);
            return;
        }

        if (down) {
            g_state.holdingJump = true;

            if (g_state.cfg.waveAssist && m_player1->m_isDart && g_state.cfg.tpsWindow > 0) {
                int win = g_state.cfg.tpsWindow;
                if (wavePathHitsUp(this, m_player1, win, true)) {
                    g_state.holdingDelayedWaveUp = true;
                    g_state.delayedWaveTicksLeft = win;
                    g_state.delayedWaveMaxTicks = win;
                    pushLog(fmt::format("Wave retenido ({} TPS)", win));
                    return;
                }
            }

            if (g_state.cfg.cubeAssist && isCubeMode(m_player1)) {
                if (m_player1->m_isOnGround) {
                    g_state.jumpedSinceGrounded = true;
                    g_state.coyoteTicks = 0;
                } else if (!g_state.jumpedSinceGrounded && g_state.coyoteTicks > 0) {
                    int lateT = 9 - g_state.coyoteTicks;
                    g_state.coyoteTicks = 0;
                    g_state.jumpedSinceGrounded = true;
                    float gravDir = m_player1->m_isUpsideDown ? -1.0f : 1.0f;
                    m_player1->m_yVelocity = 11.18 * gravDir;
                    recordSaveEvent(fmt::format("Cubo borde (+{}t)", lateT), false);
                    return;
                } else if (g_state.cfg.tpsWindow > 0) {
                    g_state.queuedCubeJumpTicks = g_state.cfg.tpsWindow;
                    g_state.initialCubeQueuedTicks = g_state.cfg.tpsWindow;
                }
            }
        } else {
            g_state.holdingJump = false;

            if (g_state.holdingDelayedWaveUp) {
                g_state.holdingDelayedWaveUp = false;
                g_state.delayedWaveTicksLeft = 0;
                recordSaveEvent("Clic Wave cancelado", true);
            }
        }

        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        float effectiveDt = dt;
        if (g_state.cfg.enabled && g_state.cfg.trainMode && !g_state.menuOpen) {
            effectiveDt = dt * (g_state.cfg.trainSpeedPct / 100.0f);
        }

        GJBaseGameLayer::processCommands(effectiveDt, isHalfTick, isLastTick);

        if (!g_state.cfg.enabled || !m_player1) return;

        if (g_state.holdingDelayedWaveUp) {
            if (!g_state.holdingJump) {
                g_state.holdingDelayedWaveUp = false;
                g_state.delayedWaveTicksLeft = 0;
            } else {
                g_state.delayedWaveTicksLeft--;
                int checkWin = std::max(4, g_state.cfg.tpsWindow / 3);
                bool safeToRiseNow = !wavePathHitsUp(this, m_player1, checkWin, true);

                if (safeToRiseNow) {
                    int waited = std::max(1, g_state.delayedWaveMaxTicks - g_state.delayedWaveTicksLeft);
                    g_state.holdingDelayedWaveUp = false;
                    g_state.delayedWaveTicksLeft = 0;
                    g_state.isSimulating = true;
                    this->handleButton(true, 1, true);
                    g_state.isSimulating = false;
                    recordSaveEvent(fmt::format("Wave acomodado (+{}t)", waited), false);
                } else if (g_state.delayedWaveTicksLeft <= 0) {
                    g_state.holdingDelayedWaveUp = false;
                    recordSaveEvent("Subida cancelada", true);
                }
            }
        }

        if (g_state.cfg.cubeAssist && isCubeMode(m_player1)) {
            if (m_player1->m_isOnGround) {
                g_state.coyoteTicks = 8;
                g_state.jumpedSinceGrounded = false;
            } else if (g_state.coyoteTicks > 0) {
                g_state.coyoteTicks--;
            }

            if (g_state.queuedCubeJumpTicks > 0) {
                if (m_player1->m_isOnGround) {
                    int earlyT = std::max(1, g_state.initialCubeQueuedTicks - g_state.queuedCubeJumpTicks + 1);
                    g_state.queuedCubeJumpTicks = 0;

                    if (!cubeJumpHitsHazard(this, m_player1, std::max(6, g_state.cfg.tpsWindow / 2), true)) {
                        g_state.jumpedSinceGrounded = true;
                        g_state.isSimulating = true;
                        this->handleButton(true, 1, true);
                        g_state.isSimulating = false;
                        recordSaveEvent(fmt::format("Cubo buffer (-{}t)", earlyT), false);
                    } else {
                        recordSaveEvent("Salto pincho evitado", true);
                    }
                } else {
                    g_state.queuedCubeJumpTicks--;
                }
            }
        }
    }
};

class $modify(AetherPlayLayerHook, PlayLayer) {
    void resetLevel() {
        g_state.holdingDelayedWaveUp = false;
        g_state.delayedWaveTicksLeft = 0;
        g_state.queuedCubeJumpTicks = 0;
        g_state.coyoteTicks = 0;
        g_state.jumpedSinceGrounded = false;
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
            if (!scene->getChildByID("aetherpulse-grid-hud"_spr)) {
                auto* gridHud = GridHudNode::create();
                gridHud->setID("aetherpulse-grid-hud"_spr);
                scene->addChild(gridHud, 8500);
            }
        });
    }
};

$on_mod(Loaded) {
    loadConfig();
}
