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
    int bufferTicks = 12;
    bool orbAssist = true;
    bool straightFly = true;
    float straightStrength = 0.65f;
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
    mod->setSavedValue("straight-strength", static_cast<double>(g_state.cfg.straightStrength));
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
// BANNER INSTANTANEO AL PULSAR TECLA C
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

// ============================================================================
// PANEL FLOTANTE PERSONALIZABLE (TECLA MAYUS / SHIFT)
// ============================================================================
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

        auto winSize = CCDirector::get()->getWinSize();
        float panelW = 430.f;
        float panelH = 265.f;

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
