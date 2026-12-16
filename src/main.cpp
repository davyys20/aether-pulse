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

        auto* bg = CCLayerColor::create({12, 10, 20, g_state.cfg.gridActive ? 190 : 110}, totalW, totalH);
        bg->setPosition({x0, y0});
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
