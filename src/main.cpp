#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/ui/Scrollbar.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/general.hpp>
#include <algorithm>
#include <cctype>
#include <map>
#include <set>

using namespace geode::prelude;

// ---- Colores del tema (cambialos aqui para cambiar todo el look) ----
static constexpr ccColor3B COL_ACCENT  = {88, 130, 255};    // instalar
static constexpr ccColor3B COL_UPDATE  = {255, 150, 40};    // actualizar
static constexpr ccColor3B COL_OK      = {58, 190, 110};    // reiniciar / al dia
static constexpr ccColor3B COL_CARD    = {33, 36, 62};
static constexpr ccColor3B COL_MUTED   = {160, 165, 195};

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
        // Si en el manifest el id quedo con ".geode" al final, quitarlo (si no, el archivo se instalaria
        // como "<id>.geode.geode" y el Hub nunca reconoceria el mod como instalado)
        while (e.id.size() > 6 && e.id.compare(e.id.size() - 6, 6, ".geode") == 0) {
            e.id.erase(e.id.size() - 6);
        }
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

// Crea una textura a partir de los bytes de una imagen (png/jpg). Devuelve con 1 referencia.
// Primero deja que el juego adivine el formato; si falla, reintenta con el formato que dice la cabecera.
template <class T>
inline CCTexture2D* textureFromData(T const& data) {
    auto attempt = [&](auto fmt) -> CCTexture2D* {
        CCTexture2D* tex = nullptr;
        auto img = new CCImage();
        bool ok = img->initWithImageData(
            const_cast<void*>(static_cast<void const*>(data.data())),
            static_cast<int>(data.size()), fmt, 0, 0, 8
        );
        if (ok) {
            auto t = new CCTexture2D();
            if (t->initWithImage(img)) tex = t; else t->release();
        }
        img->release();
        return tex;
    };
    if (auto t = attempt(CCImage::kFmtUnKnown)) return t;

    auto bytes = static_cast<unsigned char const*>(static_cast<void const*>(data.data()));
    size_t n = data.size();
    if (n > 8 && bytes[0] == 0x89 && bytes[1] == 'P') return attempt(CCImage::kFmtPng);
    if (n > 3 && bytes[0] == 0xFF && bytes[1] == 0xD8) return attempt(CCImage::kFmtJpg);
    return nullptr;
}

// Iconos ya descargados (para que al volver a abrir el Hub salgan al instante)
inline std::map<std::string, Ref<CCTexture2D>>& iconCache() {
    static std::map<std::string, Ref<CCTexture2D>> m;
    return m;
}

} // namespace hub

// ---------------------------------------------------------------- piezas de interfaz ----

// Rectangulo redondeado. El sprite tiene esquinas de ~12 px fijas, asi que para radios chicos se crea
// mas grande y se escala hacia abajo (si no, los rectangulos pequenos salen como cuadrados enormes).
static CCScale9Sprite* roundRect(float w, float h, ccColor3B c, GLubyte opacity = 255, float radius = 8.f) {
    float s = std::min(1.f, radius / 12.f);
    auto sp = CCScale9Sprite::create("square02b_001.png", {0, 0, 80, 80}, {12, 12, 56, 56});
    sp->setContentSize({w / s, h / s});
    sp->setScale(s);
    sp->setColor(c);
    sp->setOpacity(opacity);
    return sp;
}

static void resizeRound(CCScale9Sprite* sp, float w, float h) {
    float s = sp->getScale();
    sp->setContentSize({w / s, h / s});
}

// Boton en forma de pastilla (se puede meter en un CCMenuItemSpriteExtra)
static CCNode* makePill(std::string const& text, ccColor3B bg, float w, float h = 26.f, ccColor3B fg = {255, 255, 255}) {
    auto n = CCNode::create();
    n->setContentSize({w, h});
    auto b = roundRect(w, h, bg, 255, std::max(4.f, h * .36f));
    b->setAnchorPoint({0, 0});
    b->setPosition({0, 0});
    n->addChild(b);
    auto l = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
    l->setColor(fg);
    limitNodeWidth(l, w - 14.f, .5f, .15f);
    l->setPosition({w / 2, h / 2});
    n->addChild(l);
    return n;
}

// Pantalla completa del Hub
class HubLayer : public CCLayer {
protected:
    static constexpr float CARD_H = 56.f;
    static constexpr float ICON = 40.f;

    struct Row {
        hub::Entry e;
        size_t index = 0;
        bool busy = false;
        bool iconFailed = false;
        std::string iconErr;
        CCNode* card = nullptr;
        CCNode* iconHolder = nullptr;
        CCMenu* menu = nullptr;
        CCLabelBMFont* verLbl = nullptr;
        CCScale9Sprite* verBg = nullptr;
        CCLabelBMFont* info = nullptr;
        CCMenuItemSpriteExtra* btn = nullptr;
        CCNode* extra = nullptr;
        float nameRight = 0.f;
    };

    std::string m_manifestUrl;
    std::vector<std::unique_ptr<Row>> m_rows;
    std::unique_ptr<async::TaskHolder<web::WebResponse>> m_listTask;
    std::vector<std::unique_ptr<async::TaskHolder<web::WebResponse>>> m_dlTasks;
    std::vector<std::unique_ptr<async::TaskHolder<web::WebResponse>>> m_iconTasks;
    CCNode* m_listRoot = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_subtitle = nullptr;
    CCMenu* m_topMenu = nullptr;
    CCMenuItemSpriteExtra* m_allBtn = nullptr;

    float m_w = 0.f;
    float m_h = 0.f;
    float m_cardW = 0.f;
    float m_listH = 0.f;
    float m_listCy = 0.f;

    bool init() override {
        if (!CCLayer::init()) return false;
        this->setKeypadEnabled(true);

        auto size = CCDirector::get()->getWinSize();
        m_w = size.width;
        m_h = size.height;
        m_cardW = std::min(m_w - 90.f, 480.f);
        m_listH = m_h - 80.f;
        m_listCy = 18.f + m_listH / 2;

        this->setID("hub-layer");

        // fondo estandar de GD (el degradado azul de los menus)
        auto bg = CCSprite::create("GJ_gradientBG.png");
        bg->setAnchorPoint({0, 0});
        bg->setScaleX(m_w / bg->getContentWidth());
        bg->setScaleY(m_h / bg->getContentHeight());
        bg->setColor({0, 102, 255});
        bg->setID("background");
        this->addChild(bg, -10);

        // arte lateral de las esquinas, como en los menus de GD
        auto sideL = CCSprite::createWithSpriteFrameName("GJ_sideArt_001.png");
        sideL->setAnchorPoint({0, 0});
        sideL->setPosition({-1.f, -1.f});
        sideL->setID("side-art-left");
        this->addChild(sideL, -5);
        auto sideR = CCSprite::createWithSpriteFrameName("GJ_sideArt_001.png");
        sideR->setFlipX(true);
        sideR->setAnchorPoint({1, 0});
        sideR->setPosition({m_w + 1.f, -1.f});
        sideR->setID("side-art-right");
        this->addChild(sideR, -5);

        // cabecera
        auto title = CCLabelBMFont::create("Bodrio Mod Hub", "bigFont.fnt");
        title->setAnchorPoint({0, .5f});
        title->setScale(.7f);
        title->setPosition({64.f, m_h - 24.f});
        title->setID("title");
        this->addChild(title);

        m_subtitle = CCLabelBMFont::create("Conectando...", "chatFont.fnt");
        m_subtitle->setAnchorPoint({0, .5f});
        m_subtitle->setScale(.85f);
        m_subtitle->setColor({225, 235, 255});
        m_subtitle->setPosition({64.f, m_h - 46.f});
        m_subtitle->setID("subtitle");
        this->addChild(m_subtitle);

        m_topMenu = CCMenu::create();
        m_topMenu->setPosition({0, 0});
        m_topMenu->setID("top-menu");
        this->addChild(m_topMenu);

        auto backSpr = CCSprite::createWithSpriteFrameName("GJ_arrow_03_001.png");
        backSpr->setScale(.8f);
        auto backBtn = CCMenuItemSpriteExtra::create(backSpr, this, menu_selector(HubLayer::onBack));
        backBtn->setPosition({30.f, m_h - 32.f});
        backBtn->setID("back-button");
        m_topMenu->addChild(backBtn);

        auto refSpr = CCSprite::createWithSpriteFrameName("GJ_updateBtn_001.png");
        limitNodeSize(refSpr, {30.f, 30.f}, 1.f, .1f);
        auto refBtn = CCMenuItemSpriteExtra::create(refSpr, this, menu_selector(HubLayer::onRefresh));
        refBtn->setPosition({m_w - 32.f, m_h - 32.f});
        refBtn->setID("refresh-button");
        m_topMenu->addChild(refBtn);

        this->loadManifest();
        return true;
    }

    // ----- carga del manifest -----
    void loadManifest() {
        m_dlTasks.clear();
        m_iconTasks.clear();
        m_listTask = std::make_unique<async::TaskHolder<web::WebResponse>>();
        m_rows.clear();
        if (m_allBtn) {
            m_allBtn->removeFromParent();
            m_allBtn = nullptr;
        }
        if (m_listRoot) m_listRoot->removeFromParent();
        m_listRoot = CCNode::create();
        m_listRoot->setID("list-root");
        this->addChild(m_listRoot);
        m_subtitle->setString("Conectando...");

        m_status = CCLabelBMFont::create("Conectando...", "bigFont.fnt");
        m_status->setScale(.5f);
        m_status->setPosition({m_w / 2, m_listCy});
        m_status->setID("status-label");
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
        m_subtitle->setString("Sin conexion");
    }

    void buildList(std::vector<hub::Entry> entries) {
        m_status->removeFromParent();
        m_status = nullptr;

        auto scroll = ScrollLayer::create({m_cardW, m_listH});
        scroll->m_contentLayer->setLayout(
            ColumnLayout::create()
                ->setAxisReverse(true)
                ->setAxisAlignment(AxisAlignment::End)
                ->setAutoGrowAxis(m_listH)
                ->setGap(8.f)
        );

        for (auto& e : entries) {
            auto row = std::make_unique<Row>();
            row->e = std::move(e);
            row->index = m_rows.size();
            scroll->m_contentLayer->addChild(this->makeRow(*row));
            m_rows.push_back(std::move(row));
        }
        for (auto& r : m_rows) this->refresh(*r);
        scroll->m_contentLayer->updateLayout();
        scroll->scrollToTop();

        scroll->ignoreAnchorPointForPosition(false);
        scroll->setAnchorPoint({.5f, .5f});
        scroll->setPosition({m_w / 2, m_listCy});
        scroll->setID("mod-list");
        scroll->m_contentLayer->setID("content-layer");
        m_listRoot->addChild(scroll);

        auto bar = Scrollbar::create(scroll);
        bar->setPosition({m_w / 2 + m_cardW / 2 + 14.f, m_listCy});
        bar->setID("scrollbar");
        m_listRoot->addChild(bar);

        this->updateHeader();
    }

    void updateHeader() {
        if (!m_topMenu || !m_subtitle) return;
        size_t upd = 0;
        for (auto& r : m_rows) {
            if (!r->busy && hub::stateOf(r->e) == hub::State::Update) upd++;
        }
        m_subtitle->setString(fmt::format("{} mods  |  {} actualizaciones", m_rows.size(), upd).c_str());

        if (m_allBtn) {
            m_allBtn->removeFromParent();
            m_allBtn = nullptr;
        }
        if (upd > 0) {
            auto pill = makePill(fmt::format("Actualizar todo ({})", upd), COL_UPDATE, 140.f, 26.f);
            m_allBtn = CCMenuItemSpriteExtra::create(pill, this, menu_selector(HubLayer::onUpdateAll));
            m_allBtn->setPosition({m_w - 118.f, m_h - 32.f});
            m_allBtn->setID("update-all-button");
            m_topMenu->addChild(m_allBtn);
        }
    }

    // ----- tarjetas -----
    CCNode* makePlaceholder(std::string const& name) {
        auto holder = CCNode::create();
        char c = (!name.empty() && static_cast<unsigned char>(name[0]) < 128)
            ? static_cast<char>(toupper(static_cast<unsigned char>(name[0]))) : '?';
        auto lbl = CCLabelBMFont::create(std::string(1, c).c_str(), "bigFont.fnt");
        lbl->setScale(.8f);
        lbl->setColor(COL_ACCENT);
        holder->addChild(lbl);
        return holder;
    }

    void setIcon(Row& r, CCTexture2D* tex) {
        auto spr = CCSprite::createWithTexture(tex);
        limitNodeSize(spr, {ICON - 4.f, ICON - 4.f}, 1.f, .02f);
        r.iconHolder->removeAllChildrenWithCleanup(true);
        r.iconHolder->addChild(spr);
    }

    void markIconFailed(Row& r, std::string const& why) {
        if (r.iconFailed) return;
        r.iconFailed = true;
        r.iconErr = why;
        // puntito rojo con "!" en la esquina del icono: no se pudo cargar la imagen
        auto dot = roundRect(14.f, 14.f, {220, 60, 60}, 255, 5.f);
        dot->setPosition({ICON / 2 - 2.f, ICON / 2 - 2.f});
        r.iconHolder->addChild(dot, 5);
        auto ex = CCLabelBMFont::create("!", "bigFont.fnt");
        ex->setScale(.35f);
        ex->setPosition({ICON / 2 - 2.f, ICON / 2 - 2.f});
        r.iconHolder->addChild(ex, 6);
        if (!r.busy) this->refresh(r);   // muestra el motivo en la linea de descripcion
    }

    // Descripcion; si el icono fallo, se agrega el motivo en rojo claro para poder diagnosticarlo
    std::string describe(Row const& r) {
        if (!r.iconFailed) return r.e.description;
        return r.e.description + "   [icono: " + r.iconErr + "]";
    }

    CCNode* makeRow(Row& r) {
        auto card = CCNode::create();
        card->setContentSize({m_cardW, CARD_H});
        card->setID(r.e.id);   // el id del mod: asi otros mods pueden encontrar cada tarjeta
        r.card = card;

        auto bg = roundRect(m_cardW, CARD_H, COL_CARD, 255, 12.f);
        bg->setAnchorPoint({0, 0});
        bg->setPosition({0, 0});
        bg->setID("background");
        card->addChild(bg);

        // caja del icono
        auto box = roundRect(ICON, ICON, {20, 22, 38}, 255, 9.f);
        box->setPosition({32.f, CARD_H / 2});
        box->setID("icon-box");
        card->addChild(box);

        r.iconHolder = CCNode::create();
        r.iconHolder->setPosition({32.f, CARD_H / 2});
        r.iconHolder->addChild(this->makePlaceholder(r.e.name));
        r.iconHolder->setID("icon");
        card->addChild(r.iconHolder);

        // nombre + etiqueta de version
        auto nameLbl = CCLabelBMFont::create(r.e.name.c_str(), "bigFont.fnt");
        nameLbl->setAnchorPoint({0, .5f});
        nameLbl->setPosition({64.f, CARD_H - 17.f});
        limitNodeWidth(nameLbl, m_cardW - 64.f - 100.f - 70.f, .5f, .2f);
        nameLbl->setID("name");
        card->addChild(nameLbl);
        r.nameRight = 64.f + nameLbl->getScaledContentWidth();

        r.verBg = roundRect(40.f, 14.f, {54, 58, 98}, 255, 5.f);
        r.verBg->setAnchorPoint({0, .5f});
        r.verBg->setID("version-background");
        card->addChild(r.verBg);
        r.verLbl = CCLabelBMFont::create("", "chatFont.fnt");
        r.verLbl->setScale(.6f);
        r.verLbl->setColor({190, 196, 235});
        r.verLbl->setID("version");
        card->addChild(r.verLbl);

        // descripcion / estado
        r.info = CCLabelBMFont::create("", "chatFont.fnt");
        r.info->setAnchorPoint({0, .5f});
        r.info->setPosition({64.f, 16.f});
        r.info->setID("description");
        card->addChild(r.info);

        r.menu = CCMenu::create();
        r.menu->setPosition({0, 0});
        r.menu->setID("action-menu");
        card->addChild(r.menu);

        // icono (con cache; si falla se marca con un "!" rojo)
        if (!r.e.icon.empty()) {
            auto& cache = hub::iconCache();
            auto it = cache.find(r.e.icon);
            if (it != cache.end()) {
                this->setIcon(r, it->second);
            } else {
                auto h = std::make_unique<async::TaskHolder<web::WebResponse>>();
                Row* rp = &r;
                std::string url = r.e.icon;
                h->spawn(web::WebRequest().get(url), [this, rp, url](web::WebResponse res) {
                    if (!res.ok()) {
                        log::warn("Icono {}: HTTP {}", url, res.code());
                        return this->markIconFailed(*rp, fmt::format("HTTP {}", res.code()));
                    }
                    auto tex = hub::textureFromData(res.data());
                    if (!tex) {
                        log::warn("Icono {}: la imagen no es valida", url);
                        return this->markIconFailed(*rp, "imagen no valida");
                    }
                    hub::iconCache()[url] = Ref<CCTexture2D>(tex);
                    tex->release();
                    this->setIcon(*rp, hub::iconCache()[url]);
                });
                m_iconTasks.push_back(std::move(h));
            }
        }
        return card;
    }

    void setVersion(Row& r, std::string const& text) {
        r.verLbl->setString(text.c_str());
        float w = r.verLbl->getScaledContentWidth() + 14.f;
        float x = r.nameRight + 8.f;
        float y = CARD_H - 17.f;
        resizeRound(r.verBg, w, 14.f);
        r.verBg->setPosition({x, y});
        r.verLbl->setPosition({x + w / 2, y});
    }

    void setInfo(Row& r, std::string const& text, ccColor3B color) {
        r.info->setString(text.c_str());
        r.info->setColor(color);
        limitNodeWidth(r.info, m_cardW - 64.f - 110.f, .65f, .25f);
    }

    // Actualiza texto y control (boton/icono) segun el estado actual del mod
    void refresh(Row& r) {
        using hub::State;
        if (r.btn) { r.btn->removeFromParent(); r.btn = nullptr; }
        if (r.extra) { r.extra->removeFromParent(); r.extra = nullptr; }

        auto mod = Loader::get()->getInstalledMod(r.e.id);
        this->setVersion(r, hub::vstr(mod ? mod->getVersion().toVString() : r.e.version));

        CCPoint pos = {m_cardW - 54.f, CARD_H / 2};

        auto addButton = [&](std::string const& text, ccColor3B col) {
            r.btn = CCMenuItemSpriteExtra::create(
                makePill(text, col, 88.f, 28.f), this, menu_selector(HubLayer::onAction)
            );
            r.btn->setTag(static_cast<int>(r.index));
            r.btn->setPosition(pos);
            r.btn->setID("action-button");
            r.menu->addChild(r.btn);
        };

        if (r.busy) {
            this->setInfo(r, "Descargando...", COL_ACCENT);
            auto spin = CCSprite::createWithSpriteFrameName("loadingCircle.png");
            limitNodeSize(spin, {22.f, 22.f}, 1.f, .1f);
            spin->setPosition(pos);
            spin->runAction(CCRepeatForever::create(CCRotateBy::create(1.f, 360.f)));
            spin->setID("loading-spinner");
            r.card->addChild(spin);
            r.extra = spin;
            return;
        }

        switch (hub::stateOf(r.e)) {
            case State::New:
                this->setInfo(r, this->describe(r), r.iconFailed ? ccColor3B{255, 160, 160} : COL_MUTED);
                addButton("Instalar", COL_ACCENT);
                break;
            case State::Update:
                this->setInfo(r, fmt::format("Actualizacion disponible: {}",
                    hub::vstr(r.e.version)), COL_UPDATE);
                addButton("Actualizar", COL_UPDATE);
                break;
            case State::UpToDate: {
                this->setInfo(r, this->describe(r), r.iconFailed ? ccColor3B{255, 160, 160} : COL_MUTED);
                auto pill = makePill("Al dia", {48, 52, 84}, 88.f, 28.f, {150, 156, 195});
                pill->setAnchorPoint({.5f, .5f});
                pill->setPosition(pos);
                pill->setID("up-to-date-label");
                r.card->addChild(pill);
                r.extra = pill;
                break;
            }
            case State::Restart:
                this->setInfo(r, "Reinicia el juego para aplicar", COL_OK);
                addButton("Reiniciar", COL_OK);
                break;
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
        this->updateHeader();
    }

    void download(Row& r) {
        if (r.busy) return;
        r.busy = true;
        this->refresh(r);
        this->updateHeader();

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
                this->updateHeader();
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
        s->setID("hub-scene");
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
