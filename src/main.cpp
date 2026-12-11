#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/ui/Scrollbar.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/general.hpp>
#include <set>

using namespace geode::prelude;

namespace hub {

struct Entry {
    std::string id;
    std::string name;
    std::string description;
    std::string version;
    std::string url;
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

} // namespace hub

class HubPopup : public Popup {
protected:
    static constexpr float POPUP_W = 400.f;
    static constexpr float POPUP_H = 290.f;
    static constexpr float LIST_W = 340.f;
    static constexpr float LIST_H = 168.f;
    static constexpr float LIST_Y = 6.f;
    static constexpr float ROW_H = 48.f;

    struct Row {
        hub::Entry e;
        CCLabelBMFont* info = nullptr;
        ButtonSprite* btnSpr = nullptr;
        CCMenuItemSpriteExtra* btn = nullptr;
    };

    std::string m_manifestUrl;
    std::vector<std::unique_ptr<Row>> m_rows;
    async::TaskHolder<web::WebResponse> m_listTask;
    std::vector<std::unique_ptr<async::TaskHolder<web::WebResponse>>> m_dlTasks;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_subtitle = nullptr;

    bool init() {
        if (!Popup::init(POPUP_W, POPUP_H, "GJ_square05.png")) return false;
        this->setTitle("Bodrio Mod Hub");

        m_subtitle = CCLabelBMFont::create("", "chatFont.fnt");
        m_subtitle->setScale(.7f);
        m_subtitle->setOpacity(180);
        m_mainLayer->addChildAtPosition(m_subtitle, Anchor::Top, {0.f, -42.f});

        m_status = CCLabelBMFont::create("Conectando...", "bigFont.fnt");
        m_status->setScale(.5f);
        m_mainLayer->addChildAtPosition(m_status, Anchor::Center, {0.f, LIST_Y});

        m_manifestUrl = hub::manifestURL();
        m_listTask.spawn(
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
        return true;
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

        auto listBg = CCScale9Sprite::create("square02b_001.png", {0, 0, 80, 80});
        listBg->setContentSize({LIST_W + 10.f, LIST_H + 10.f});
        listBg->setColor({0, 0, 0});
        listBg->setOpacity(110);
        m_mainLayer->addChildAtPosition(listBg, Anchor::Center, {0.f, LIST_Y});

        auto scroll = ScrollLayer::create({LIST_W, LIST_H});
        scroll->m_contentLayer->setLayout(
            ColumnLayout::create()
                ->setAxisReverse(true)
                ->setAxisAlignment(AxisAlignment::End)
                ->setAutoGrowAxis(LIST_H)
                ->setGap(3.f)
        );

        for (auto& e : entries) {
            auto row = std::make_unique<Row>();
            row->e = std::move(e);
            auto node = this->makeRow(*row, m_rows.size());
            scroll->m_contentLayer->addChild(node);
            this->refresh(*row);
            m_rows.push_back(std::move(row));
        }
        scroll->m_contentLayer->updateLayout();
        scroll->scrollToTop();

        scroll->ignoreAnchorPointForPosition(false);
        scroll->setAnchorPoint({.5f, .5f});
        m_mainLayer->addChildAtPosition(scroll, Anchor::Center, {0.f, LIST_Y});
        m_mainLayer->addChildAtPosition(
            Scrollbar::create(scroll), Anchor::Center, {LIST_W / 2 + 18.f, LIST_Y}
        );

        // Boton "Actualizar todo"
        auto allSpr = ButtonSprite::create("Actualizar todo", "goldFont.fnt", "GJ_button_01.png", .8f);
        allSpr->setScale(.75f);
        auto allBtn = CCMenuItemSpriteExtra::create(allSpr, this, menu_selector(HubPopup::onUpdateAll));
        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        menu->addChild(allBtn);
        m_mainLayer->addChildAtPosition(menu, Anchor::Bottom, {0.f, 30.f});
        allBtn->setPosition({0, 0});

        this->updateSubtitle();
    }

    void updateSubtitle() {
        size_t upd = 0;
        for (auto& r : m_rows) if (hub::stateOf(r->e) == hub::State::Update) upd++;
        m_subtitle->setString(
            fmt::format("{} mods  |  {} actualizaciones", m_rows.size(), upd).c_str()
        );
    }

    CCNode* makeRow(Row& r, size_t index) {
        auto row = CCNode::create();
        row->setContentSize({LIST_W, ROW_H});

        auto bg = CCScale9Sprite::create("square02b_001.png", {0, 0, 80, 80});
        bg->setContentSize(row->getContentSize());
        bg->setAnchorPoint({0, 0});
        bg->setColor(index % 2 ? ccColor3B{36, 40, 64} : ccColor3B{48, 52, 78});
        bg->setOpacity(230);
        row->addChild(bg);

        auto nameLbl = CCLabelBMFont::create(r.e.name.c_str(), "bigFont.fnt");
        nameLbl->setAnchorPoint({0, .5f});
        nameLbl->setPosition({10.f, ROW_H - 12.f});
        limitNodeWidth(nameLbl, LIST_W - 10.f - 100.f, .5f, .2f);
        row->addChild(nameLbl);

        auto descLbl = CCLabelBMFont::create(r.e.description.c_str(), "chatFont.fnt");
        descLbl->setAnchorPoint({0, .5f});
        descLbl->setPosition({10.f, ROW_H / 2 - 2.f});
        limitNodeWidth(descLbl, LIST_W - 10.f - 100.f, .55f, .25f);
        descLbl->setOpacity(190);
        row->addChild(descLbl);

        r.info = CCLabelBMFont::create("", "chatFont.fnt");
        r.info->setAnchorPoint({0, .5f});
        r.info->setPosition({10.f, 9.f});
        r.info->setColor({150, 220, 255});
        row->addChild(r.info);

        r.btnSpr = ButtonSprite::create("Instalar", "goldFont.fnt", "GJ_button_01.png", .8f);
        r.btnSpr->setScale(.65f);
        r.btn = CCMenuItemSpriteExtra::create(r.btnSpr, this, menu_selector(HubPopup::onAction));
        r.btn->setTag(static_cast<int>(index));
        r.btn->setPosition({LIST_W - 46.f, ROW_H / 2});

        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        menu->addChild(r.btn);
        row->addChild(menu);
        return row;
    }

    // Actualiza texto y boton segun el estado actual del mod
    void refresh(Row& r) {
        using hub::State;
        auto mod = Loader::get()->getInstalledMod(r.e.id);
        switch (hub::stateOf(r.e)) {
            case State::New:
                r.info->setString(fmt::format("No instalado  |  Disponible: {}", r.e.version).c_str());
                r.btnSpr->setString("Instalar");
                r.btn->setEnabled(true);
                break;
            case State::Update:
                r.info->setString(fmt::format(
                    "Instalada: {}  ->  Nueva: {}", mod ? mod->getVersion().toVString() : "?", r.e.version
                ).c_str());
                r.btnSpr->setString("Actualizar");
                r.btn->setEnabled(true);
                break;
            case State::UpToDate:
                r.info->setString(fmt::format(
                    "Al dia ({})", mod ? mod->getVersion().toVString() : r.e.version
                ).c_str());
                r.btnSpr->setString("Al dia");
                r.btn->setEnabled(false);
                break;
            case State::Restart:
                r.info->setString("Descargado: reinicia el juego para aplicar");
                r.btnSpr->setString("Reiniciar");
                r.btn->setEnabled(true);
                break;
        }
        r.info->setColor({150, 220, 255});
    }

    void onAction(CCObject* sender) {
        auto idx = static_cast<size_t>(static_cast<CCNode*>(sender)->getTag());
        if (idx >= m_rows.size()) return;
        auto& r = *m_rows[idx];
        if (hub::stateOf(r.e) == hub::State::Restart) {
            game::restart();
            return;
        }
        this->download(r);
    }

    void onUpdateAll(CCObject*) {
        for (auto& r : m_rows) {
            if (hub::stateOf(r->e) == hub::State::Update) this->download(*r);
        }
    }

    void rowFail(Row& r, std::string const& msg) {
        this->refresh(r);
        r.info->setString(msg.c_str());
        r.info->setColor({255, 110, 110});
    }

    void download(Row& r) {
        r.btn->setEnabled(false);
        r.btnSpr->setString("...");
        r.info->setString("Descargando...");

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
                std::filesystem::path dest;
                if (auto mod = Loader::get()->getInstalledMod(rp->e.id)) {
                    dest = mod->getPackagePath();
                } else {
                    dest = dirs::getModsDir() / (rp->e.id + ".geode");
                }
                auto tmp = dest;
                tmp += ".part";

                if (auto w = file::writeBinary(tmp, data); !w) {
                    return this->rowFail(*rp, "No se pudo guardar el archivo");
                }
                std::error_code ec;
                std::filesystem::rename(tmp, dest, ec);
                if (ec) {
                    std::filesystem::remove(tmp, ec);
                    return this->rowFail(*rp, "No se pudo reemplazar el mod (esta en uso?)");
                }

                hub::pendingRestart().insert(rp->e.id);
                this->refresh(*rp);
                this->updateSubtitle();
            }
        );
        m_dlTasks.push_back(std::move(holder));
    }

public:
    static HubPopup* create() {
        auto ret = new HubPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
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
        HubPopup::create()->show();
    }
};
