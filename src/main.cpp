#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/ui/Scrollbar.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/general.hpp>
#include <set>

using namespace geode::prelude;

// ---- Colores del tema (cambialos aqui para cambiar todo el look) ----
static constexpr ccColor3B ACCENT_LIGHT = {235, 85, 105};
static constexpr ccColor3B ACCENT_DARK  = {140, 36, 58};
static constexpr ccColor3B ACCENT_TEXT  = {255, 150, 170};

namespace hub {

struct Entry {
    std::string id;
    std::string name;
    std::string description;
    std::string version;
    std::string url;
    std::string icon;   // opcional
};

enum class State { New, Update, UpToDate, Restart };

// Mods descargados en esta sesion: ya estan en la carpeta, pero necesitan reiniciar el juego
inline std::set<std::string>& pendingRestart() {
    static std::set<std::string> s;
    return s;
}

inline std::string manifestURL() {
    return Mod::get()->getSettingValue<std::string>("manifest-url");
}

inline std::string baseOf(std::string const& url) {
    auto p = url.rfind('/');
    return p == std::string::npos ? url : url.substr(0, p + 1);
}

// Acepta URLs absolutas https o rutas relativas al manifest (ej. "mods/archivo.geode")
inline std::string resolve(std::string const& base, std::string const& u) {
    if (u.rfind("https://", 0) == 0) return u;
    if (u.find("://") != std::string::npos) return "";   // http:// u otros: rechazados
    std::string r = u;
    while (!r.empty() && r.front() == '/') r.erase(r.begin());
    return base + r;
}

inline std::string vstr(std::string v) {
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) return v;
    return "v" + v;
}

inline std::vector<Entry> parse(std::string const& manifestUrl, matjson::Value const& json) {
    std::vector<Entry> out;
    auto arr = json["mods"].asArray();
    if (!arr) return out;
    auto base = baseOf(manifestUrl);
    for (auto const& m : arr.unwrap()) {
        Entry e;
        e.id = m["id"].asString().unwrapOr("");
        auto u = m["url"].asString().unwrapOr("");
        if (e.id.empty() || u.empty()) continue;
        e.name = m["name"].asString().unwrapOr(e.id);
        e.description = m["description"].asString().unwrapOr("");
        e.version = m["version"].asString().unwrapOr("0.0.0");
        e.url = resolve(base, u);
        if (e.url.empty()) continue;
        auto ic = m["icon"].asString().unwrapOr("");
        if (!ic.empty()) e.icon = resolve(base, ic);
        out.push_back(std::move(e));
    }
    return out;
}

inline State stateOf(Entry const& e) {
    if (pendingRestart().count(e.id)) return State::Restart;
    auto mod = Loader::get()->getInstalledMod(e.id);
    if (!mod) return State::New;
    auto v = VersionInfo::parse(e.version);
    if (v && v.unwrap() > mod->getVersion()) return State::Update;
    return State::UpToDate;
}

// Crea un sprite a partir de los bytes de una imagen (png/jpg)
template <class T>
inline CCSprite* spriteFromData(T const& data) {
    CCSprite* spr = nullptr;
    auto img = new CCImage();
    bool ok = img->initWithImageData(
        const_cast<void*>(static_cast<void const*>(data.data())),
        static_cast<int>(data.size()), CCImage::kFmtUnKnown, 0, 0, 8
    );
    if (ok) {
        auto tex = new CCTexture2D();
        if (tex->initWithImage(img)) spr = CCSprite::createWithTexture(tex);
        tex->release();
    }
    img->release();
    return spr;
}

} // namespace hub

// Pantalla completa del Hub
class HubLayer : public CCLayer {
protected:
    // medidas del marco (unidades de GD)
    static constexpr float FW = 400.f;      // ancho del marco
    static constexpr float HEADER_H = 32.f;
    static constexpr float BODY_H = 182.f;
    static constexpr float FOOTER_H = 26.f;
    static constexpr float POST_W = 22.f;
    static constexpr float LIST_W = 338.f;
    static constexpr float LIST_H = 178.f;
    static constexpr float ROW_H = 46.f;

    struct Row {
        hub::Entry e;
        size_t index = 0;
        bool busy = false;
        CCNode* rowNode = nullptr;
        CCNode* iconHolder = nullptr;
        CCMenu* menu = nullptr;
        CCLabelBMFont* verLbl = nullptr;
        CCLabelBMFont* info = nullptr;
        CCMenuItemSpriteExtra* btn = nullptr;
        CCNode* extra = nullptr;
    };

    std::string m_manifestUrl;
    std::vector<std::unique_ptr<Row>> m_rows;
    std::unique_ptr<async::TaskHolder<web::WebResponse>> m_listTask;
    std::vector<std::unique_ptr<async::TaskHolder<web::WebResponse>>> m_dlTasks;
    std::vector<std::unique_ptr<async::TaskHolder<web::WebResponse>>> m_iconTasks;
    CCNode* m_listRoot = nullptr;
    CCLabelBMFont* m_status = nullptr;

    float m_cx = 0.f;
    float m_bodyY0 = 0.f;

    // ----- utilidades de dibujo -----
    CCLayerColor* rect(float x, float y, float w, float h, ccColor4B c) {
        auto r = CCLayerColor::create(c, w, h);
        r->setPosition({x, y});
        return r;
    }
    CCLayerGradient* grad(float x, float y, float w, float h, ccColor3B top, ccColor3B bottom) {
        auto g = CCLayerGradient::create(
            ccc4(top.r, top.g, top.b, 255), ccc4(bottom.r, bottom.g, bottom.b, 255)
        );
        g->setContentSize({w, h});
        g->setPosition({x, y});
        return g;
    }

    bool init() override {
        if (!CCLayer::init()) return false;
        this->setKeypadEnabled(true);

        auto size = CCDirector::get()->getWinSize();
        m_cx = size.width / 2;
        float left = m_cx - FW / 2;
        float top = size.height - 33.f;
        float headerY0 = top - HEADER_H;
        m_bodyY0 = headerY0 - BODY_H;
        float footerY0 = m_bodyY0 - FOOTER_H;

        // fondo gris oscuro
        this->addChild(CCLayerColor::create(ccc4(40, 41, 45, 255), size.width, size.height), -10);

        // contorno blanco del marco
        this->addChild(rect(left - 2.5f, footerY0 - 2.5f, FW + 5.f, top - footerY0 + 5.f, ccc4(255, 255, 255, 255)));
        // cuerpo oscuro
        this->addChild(rect(left, m_bodyY0, FW, BODY_H, ccc4(22, 24, 32, 255)));
        this->addChild(rect(left + POST_W + 1.f, m_bodyY0, FW - 2 * POST_W - 2.f, BODY_H, ccc4(32, 34, 46, 255)));
        // postes laterales
        this->addChild(grad(left, m_bodyY0, POST_W, BODY_H, ACCENT_LIGHT, ACCENT_DARK));
        this->addChild(grad(left + FW - POST_W, m_bodyY0, POST_W, BODY_H, ACCENT_LIGHT, ACCENT_DARK));
        // cabecera y pie
        this->addChild(grad(left, headerY0, FW, HEADER_H, ACCENT_LIGHT, ACCENT_DARK));
        this->addChild(grad(left, footerY0, FW, FOOTER_H, ACCENT_LIGHT, ACCENT_DARK));
        this->addChild(rect(left, headerY0 - 1.f, FW, 1.5f, ccc4(0, 0, 0, 200)));
        this->addChild(rect(left, m_bodyY0 - 0.5f, FW, 1.5f, ccc4(0, 0, 0, 200)));
        // detalle del pie (pestana central)
        this->addChild(rect(m_cx - 25.f, footerY0 - 6.f, 50.f, 8.f, ccc4(ACCENT_DARK.r, ACCENT_DARK.g, ACCENT_DARK.b, 255)));

        auto title = CCLabelBMFont::create("Bodrio Mod Hub", "bigFont.fnt");
        title->setScale(.75f);
        title->setPosition({m_cx, headerY0 + HEADER_H / 2});
        this->addChild(title);

        // menu: volver, refrescar, actualizar todo
        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        this->addChild(menu);

        auto backSpr = CCSprite::createWithSpriteFrameName("GJ_arrow_03_001.png");
        auto backBtn = CCMenuItemSpriteExtra::create(backSpr, this, menu_selector(HubLayer::onBack));
        backBtn->setPosition({25.f, size.height - 25.f});
        menu->addChild(backBtn);

        auto refSpr = CCSprite::createWithSpriteFrameName("GJ_updateBtn_001.png");
        limitNodeSize(refSpr, {30.f, 30.f}, 1.f, .1f);
        auto refBtn = CCMenuItemSpriteExtra::create(refSpr, this, menu_selector(HubLayer::onRefresh));
        refBtn->setPosition({size.width - 30.f, size.height - 24.f});
        menu->addChild(refBtn);

        auto allSpr = ButtonSprite::create("Actualizar todo", "goldFont.fnt", "GJ_button_04.png", .8f);
        allSpr->setScale(.8f);
        auto allBtn = CCMenuItemSpriteExtra::create(allSpr, this, menu_selector(HubLayer::onUpdateAll));
        allBtn->setPosition({m_cx, 20.f});
        menu->addChild(allBtn);

        this->loadManifest();
        return true;
    }

    // ----- carga del manifest -----
    void loadManifest() {
        m_dlTasks.clear();
        m_iconTasks.clear();
        m_listTask = std::make_unique<async::TaskHolder<web::WebResponse>>();
        m_rows.clear();
        if (m_listRoot) m_listRoot->removeFromParent();
        m_listRoot = CCNode::create();
        this->addChild(m_listRoot);

        m_status = CCLabelBMFont::create("Conectando...", "bigFont.fnt");
        m_status->setScale(.5f);
        m_status->setPosition({m_cx, m_bodyY0 + BODY_H / 2});
        m_listRoot->addChild(m_status);

        m_manifestUrl = hub::manifestURL();
        m_listTask->spawn(
            web::WebRequest().get(m_manifestUrl),
            [this](web::WebResponse res) {
                if (!res.ok()) return this->fail(fmt::format("Error HTTP {}", res.code()));
                auto json = res.json();
                if (!json) return this->fail("manifest.json invalido");
                auto entries = hub::parse(m_manifestUrl, json.unwrap());
                if (entries.empty()) return this->fail("No hay mods en el manifest");
                this->buildList(std::move(entries));
            }
        );
    }

    void fail(std::string const& msg) {
        if (m_status) {
            m_status->setString(msg.c_str());
            m_status->setColor({255, 100, 100});
        }
    }

    void buildList(std::vector<hub::Entry> entries) {
        m_status->removeFromParent();
        m_status = nullptr;

        auto scroll = ScrollLayer::create({LIST_W, LIST_H});
        scroll->m_contentLayer->setLayout(
            ColumnLayout::create()
                ->setAxisReverse(true)
                ->setAxisAlignment(AxisAlignment::End)
                ->setAutoGrowAxis(LIST_H)
                ->setGap(0.f)
        );

        for (auto& e : entries) {
            auto row = std::make_unique<Row>();
            row->e = std::move(e);
            row->index = m_rows.size();
            scroll->m_contentLayer->addChild(this->makeRow(*row));
            this->refresh(*row);
            m_rows.push_back(std::move(row));
        }
        scroll->m_contentLayer->updateLayout();
        scroll->scrollToTop();

        scroll->ignoreAnchorPointForPosition(false);
        scroll->setAnchorPoint({.5f, .5f});
        float listCx = m_cx - FW / 2 + POST_W + 2.f + LIST_W / 2;
        scroll->setPosition({listCx, m_bodyY0 + BODY_H / 2});
        m_listRoot->addChild(scroll);

        auto bar = Scrollbar::create(scroll);
        bar->setPosition({m_cx + FW / 2 - POST_W - 6.f, m_bodyY0 + BODY_H / 2});
        m_listRoot->addChild(bar);
    }

    // ----- filas -----
    CCNode* makePlaceholder(std::string const& name) {
        auto holder = CCNode::create();
        auto bg = CCScale9Sprite::create("square02b_001.png", {0, 0, 80, 80});
        bg->setContentSize({32.f, 32.f});
        bg->setColor(ACCENT_DARK);
        holder->addChild(bg);
        char c = (!name.empty() && static_cast<unsigned char>(name[0]) < 128)
            ? static_cast<char>(toupper(static_cast<unsigned char>(name[0]))) : '?';
        auto lbl = CCLabelBMFont::create(std::string(1, c).c_str(), "bigFont.fnt");
        lbl->setScale(.7f);
        holder->addChild(lbl);
        return holder;
    }

    CCNode* makeRow(Row& r) {
        auto row = CCNode::create();
        row->setContentSize({LIST_W, ROW_H});
        r.rowNode = row;

        row->addChild(rect(0, 0, LIST_W, ROW_H,
            r.index % 2 ? ccc4(46, 48, 64, 255) : ccc4(38, 40, 54, 255)));

        r.iconHolder = CCNode::create();
        r.iconHolder->setPosition({26.f, ROW_H / 2});
        r.iconHolder->addChild(this->makePlaceholder(r.e.name));
        row->addChild(r.iconHolder);

        auto nameLbl = CCLabelBMFont::create(r.e.name.c_str(), "bigFont.fnt");
        nameLbl->setAnchorPoint({0, .5f});
        nameLbl->setPosition({52.f, ROW_H - 14.f});
        limitNodeWidth(nameLbl, 170.f, .55f, .2f);
        row->addChild(nameLbl);

        r.verLbl = CCLabelBMFont::create("", "chatFont.fnt");
        r.verLbl->setAnchorPoint({0, .5f});
        r.verLbl->setScale(.6f);
        r.verLbl->setColor(ACCENT_TEXT);
        r.verLbl->setPosition({52.f + nameLbl->getScaledContentWidth() + 6.f, ROW_H - 14.f});
        row->addChild(r.verLbl);

        r.info = CCLabelBMFont::create("", "chatFont.fnt");
        r.info->setAnchorPoint({0, .5f});
        r.info->setPosition({52.f, 13.f});
        row->addChild(r.info);

        r.menu = CCMenu::create();
        r.menu->setPosition({0, 0});
        row->addChild(r.menu);

        // icono opcional descargado del manifest
        if (!r.e.icon.empty()) {
            auto h = std::make_unique<async::TaskHolder<web::WebResponse>>();
            Row* rp = &r;
            h->spawn(web::WebRequest().get(r.e.icon), [rp](web::WebResponse res) {
                if (!res.ok()) return;
                auto spr = hub::spriteFromData(res.data());
                if (!spr) return;
                limitNodeSize(spr, {32.f, 32.f}, 1.f, .05f);
                rp->iconHolder->removeAllChildrenWithCleanup(true);
                rp->iconHolder->addChild(spr);
            });
            m_iconTasks.push_back(std::move(h));
        }
        return row;
    }

    void setInfo(Row& r, std::string const& text, ccColor3B color) {
        r.info->setString(text.c_str());
        r.info->setColor(color);
        limitNodeWidth(r.info, LIST_W - 52.f - 70.f, .6f, .25f);
    }

    // Actualiza texto y control (boton/icono) segun el estado actual del mod
    void refresh(Row& r) {
        using hub::State;
        if (r.btn) { r.btn->removeFromParent(); r.btn = nullptr; }
        if (r.extra) { r.extra->removeFromParent(); r.extra = nullptr; }

        auto mod = Loader::get()->getInstalledMod(r.e.id);
        r.verLbl->setString(hub::vstr(mod ? mod->getVersion().toVString() : r.e.version).c_str());

        ccColor3B grey = {200, 202, 215};
        CCPoint pos = {LIST_W - 28.f, ROW_H / 2};

        auto addDownload = [&]() {
            auto spr = CCSprite::createWithSpriteFrameName("GJ_downloadBtn_001.png");
            limitNodeSize(spr, {30.f, 30.f}, 1.f, .1f);
            r.btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(HubLayer::onAction));
            r.btn->setTag(static_cast<int>(r.index));
            r.btn->setPosition(pos);
            r.menu->addChild(r.btn);
        };

        if (r.busy) {
            this->setInfo(r, "Descargando...", ACCENT_TEXT);
            auto spin = CCSprite::createWithSpriteFrameName("loadingCircle.png");
            limitNodeSize(spin, {22.f, 22.f}, 1.f, .1f);
            spin->setPosition(pos);
            spin->runAction(CCRepeatForever::create(CCRotateBy::create(1.f, 360.f)));
            r.rowNode->addChild(spin);
            r.extra = spin;
            return;
        }

        switch (hub::stateOf(r.e)) {
            case State::New:
                this->setInfo(r, r.e.description, grey);
                addDownload();
                break;
            case State::Update:
                this->setInfo(r, fmt::format("Actualizacion: {} -> {}",
                    mod ? mod->getVersion().toVString() : "?", hub::vstr(r.e.version)), ACCENT_TEXT);
                addDownload();
                break;
            case State::UpToDate: {
                this->setInfo(r, r.e.description, grey);
                auto ok = CCSprite::createWithSpriteFrameName("GJ_completesIcon_001.png");
                limitNodeSize(ok, {24.f, 24.f}, 1.f, .1f);
                ok->setPosition(pos);
                r.rowNode->addChild(ok);
                r.extra = ok;
                break;
            }
            case State::Restart: {
                this->setInfo(r, "Reinicia el juego para aplicar", ACCENT_TEXT);
                auto spr = ButtonSprite::create("Reiniciar", "goldFont.fnt", "GJ_button_01.png", .8f);
                spr->setScale(.6f);
                r.btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(HubLayer::onAction));
                r.btn->setTag(static_cast<int>(r.index));
                r.btn->setPosition({LIST_W - 40.f, ROW_H / 2});
                r.menu->addChild(r.btn);
                break;
            }
        }
    }

    // ----- acciones -----
    void onBack(CCObject*) {
        CCDirector::get()->popSceneWithTransition(.5f, PopTransition::kPopTransitionFade);
    }

    void keyBackClicked() override {
        this->onBack(nullptr);
    }

    void onRefresh(CCObject*) {
        this->loadManifest();
    }

    void onAction(CCObject* sender) {
        auto idx = static_cast<size_t>(static_cast<CCNode*>(sender)->getTag());
        if (idx >= m_rows.size()) return;
        auto& r = *m_rows[idx];
        if (hub::stateOf(r.e) == hub::State::Restart) {
            game::restart(true);
            return;
        }
        this->download(r);
    }

    void onUpdateAll(CCObject*) {
        for (auto& r : m_rows) {
            if (!r->busy && hub::stateOf(r->e) == hub::State::Update) this->download(*r);
        }
    }

    void rowFail(Row& r, std::string const& msg) {
        r.busy = false;
        this->refresh(r);
        this->setInfo(r, msg, {255, 110, 110});
    }

    void download(Row& r) {
        if (r.busy) return;
        r.busy = true;
        this->refresh(r);

        auto holder = std::make_unique<async::TaskHolder<web::WebResponse>>();
        Row* rp = &r;
        holder->spawn(
            web::WebRequest().get(r.e.url),
            [this, rp](web::WebResponse res) {
                if (!res.ok()) return this->rowFail(*rp, fmt::format("Error HTTP {}", res.code()));

                auto const& data = res.data();
                // Un .geode es un zip: debe empezar por "PK" y tener un tamano razonable
                if (data.size() < 4 || data.size() > 100u * 1024u * 1024u || data[0] != 'P' || data[1] != 'K') {
                    return this->rowFail(*rp, "El archivo descargado no es un .geode valido");
                }

                // Si ya esta instalado, reemplaza su archivo; si no, crea <id>.geode en la carpeta de mods
                auto mod = Loader::get()->getInstalledMod(rp->e.id);
                auto dest = mod ? mod->getPackagePath() : (dirs::getModsDir() / (rp->e.id + ".geode"));

                if (auto w = file::writeBinary(dest, data); !w) {
                    return this->rowFail(*rp, "No se pudo guardar el mod (esta en uso?)");
                }

                hub::pendingRestart().insert(rp->e.id);
                rp->busy = false;
                this->refresh(*rp);
            }
        );
        m_dlTasks.push_back(std::move(holder));
    }

public:
    static HubLayer* create() {
        auto ret = new HubLayer();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    static CCScene* scene() {
        auto s = CCScene::create();
        s->addChild(HubLayer::create());
        return s;
    }
};

class $modify(HubMenuLayer, MenuLayer) {
    struct Fields {
        async::TaskHolder<web::WebResponse> checkTask;
    };

    bool init() {
        if (!MenuLayer::init()) return false;

        auto spr = CCSprite::createWithSpriteFrameName("GJ_downloadBtn_001.png");
        spr->setScale(.7f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(HubMenuLayer::onHub));
        btn->setID("mod-hub-button"_spr);

        if (auto menu = this->getChildByID("bottom-menu")) {
            menu->addChild(btn);
            menu->updateLayout();
        }

        // Busca actualizaciones una vez por sesion y avisa con una notificacion
        static bool checked = false;
        if (!checked && Mod::get()->getSettingValue<bool>("check-on-startup")) {
            checked = true;
            auto url = hub::manifestURL();
            m_fields->checkTask.spawn(
                web::WebRequest().get(url),
                [url](web::WebResponse res) {
                    if (!res.ok()) return;
                    auto json = res.json();
                    if (!json) return;
                    int n = 0;
                    for (auto const& e : hub::parse(url, json.unwrap())) {
                        if (hub::stateOf(e) == hub::State::Update) n++;
                    }
                    if (n > 0) {
                        Notification::create(
                            fmt::format("{} actualizacion(es) de mods disponibles", n),
                            NotificationIcon::Info
                        )->show();
                    }
                }
            );
        }
        return true;
    }

    void onHub(CCObject*) {
        CCDirector::get()->pushScene(CCTransitionFade::create(.5f, HubLayer::scene()));
    }
};
