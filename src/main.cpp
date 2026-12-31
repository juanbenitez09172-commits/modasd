#include <Geode/Geode.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GJSearchObject.hpp>
#include <Geode/binding/LevelInfoLayer.hpp>
#include <Geode/binding/LevelManagerDelegate.hpp>
#include <Geode/modify/LevelSearchLayer.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/web.hpp>
#include <unordered_map>
#include "video.hpp"

using namespace geode::prelude;

namespace {
    constexpr char const* API = "https://api.impossiblelevels.com/api";
    constexpr char const* FILES = "https://static.impossiblelevels.com";
    constexpr char const* SITE = "https://impossiblelevels.com";
    constexpr float VIEW_W = 420.f;
    constexpr float VIEW_H = 208.f;
    constexpr float ROW_W = 410.f;
    constexpr float ROW_H = 70.f;
    constexpr float GAP = 5.f;
    constexpr int PAGE_SIZE = 25;

    struct Tag {
        std::string name;
        bool difficulty = false;
    };

    std::string encode(std::string const& text) {
        std::string out;
        for (unsigned char c : text) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.') out += static_cast<char>(c);
            else out += fmt::format("%{:02X}", c);
        }
        return out;
    }

    std::string youtubeId(std::string const& url) {
        for (auto marker : {"youtu.be/", "v=", "shorts/", "embed/"}) {
            auto at = url.find(marker);
            if (at == std::string::npos) continue;
            std::string id;
            for (size_t i = at + std::string_view(marker).size(); i < url.size() && id.size() < 11; i++) {
                unsigned char c = url[i];
                if (!std::isalnum(c) && c != '-' && c != '_') break;
                id += static_cast<char>(c);
            }
            if (id.size() == 11) return id;
        }
        return "";
    }

    std::string lengthText(double value) {
        int seconds = static_cast<int>(value);
        if (seconds < 60) return fmt::format("{}s", seconds);
        if (seconds % 60 == 0) return fmt::format("{}m", seconds / 60);
        return fmt::format("{}m {}s", seconds / 60, seconds % 60);
    }

    std::string rateUnit(matjson::Value const& level) {
        return level["versionPossible"].asString().unwrapOr("") == "2.2" ? "TPS" : "FPS";
    }

    // "2025-08-25T00:00:00" -> "25/08/2025"
    std::string dateText(std::string const& iso) {
        if (iso.size() < 10) return "-";
        return fmt::format("{}/{}/{}", iso.substr(8, 2), iso.substr(5, 2), iso.substr(0, 4));
    }

    std::string runText(matjson::Value const& record) {
        double start = record["startDistance"].asDouble().unwrapOr(0);
        double end = record["endDistance"].asDouble().unwrapOr(0);
        if (start > 0) return fmt::format("{}-{}%", start, end);
        return fmt::format("{}%", end);
    }

    void openWeb(std::string const& url) {
        if (url.starts_with("https://")) web::openLinkInBrowser(url);
    }

    CCLabelBMFont* addLabel(CCNode* parent, std::string const& text, char const* font, float scale,
        CCPoint pos, float anchorX, float maxWidth, int z = 3) {
        auto node = CCLabelBMFont::create(text.c_str(), font);
        node->setAnchorPoint({anchorX, .5f});
        node->setPosition(pos);
        node->limitLabelWidth(maxWidth, scale, .1f);
        parent->addChild(node, z);
        return node;
    }

    // Caja redondeada; pos es el borde izquierdo, centrada en altura.
    void addBox(CCNode* parent, CCPoint pos, CCSize size, ccColor3B color, GLubyte opacity, int z = 2) {
        auto box = CCScale9Sprite::create("square02b_001.png");
        box->setContentSize({size.width * 4, size.height * 4});
        box->setScale(.25f);
        box->setAnchorPoint({0.f, .5f});
        box->setPosition(pos);
        box->setColor(color);
        box->setOpacity(opacity);
        parent->addChild(box, z);
    }

    // Devuelve el ancho usado.
    float addChip(CCNode* parent, std::string const& text, ccColor3B color, CCPoint pos, float maxWidth) {
        auto label = CCLabelBMFont::create(text.c_str(), "chatFont.fnt");
        label->limitLabelWidth(120.f, .45f, .2f);
        float width = label->getScaledContentSize().width + 10.f;
        if (width > maxWidth) return 0.f;
        label->setPosition({pos.x + width / 2, pos.y});
        parent->addChild(label, 3);
        addBox(parent, pos, {width, 13.f}, color, 215);
        return width;
    }
}

// Menu que ignora los toques fuera del area visible del scroll
// (el recorte solo afecta lo que se dibuja).
class ClippedMenu : public CCMenu {
    CCNode* m_clip = nullptr;

    bool ccTouchBegan(CCTouch* touch, CCEvent* event) override {
        auto local = m_clip->convertToNodeSpace(touch->getLocation());
        auto size = m_clip->getContentSize();
        if (local.x < 0.f || local.y < 0.f || local.x > size.width || local.y > size.height) return false;
        return CCMenu::ccTouchBegan(touch, event);
    }

public:
    static ClippedMenu* create(CCNode* clip) {
        auto ret = new ClippedMenu();
        if (ret->init()) {
            ret->m_clip = clip;
            ret->setPosition({0.f, 0.f});
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// Pide el nivel a los servidores de GD y abre directamente su pantalla.
class LevelOpener : public LevelManagerDelegate {
    static void show(CCArray* levels) {
        if (!levels || levels->count() == 0) {
            Notification::create("No se encontro el nivel", NotificationIcon::Error)->show();
            return;
        }
        auto level = static_cast<GJGameLevel*>(levels->objectAtIndex(0));
        CCDirector::get()->pushScene(CCTransitionFade::create(.5f, LevelInfoLayer::scene(level, false)));
    }

    void finish() {
        GameLevelManager::get()->m_levelManagerDelegate = nullptr;
    }

public:
    static LevelOpener& get() {
        static LevelOpener instance;
        return instance;
    }

    void open(std::string const& id) {
        if (id.empty()) return;
        auto manager = GameLevelManager::get();
        auto search = GJSearchObject::create(SearchType::Search, id);
        std::string key = search->getKey();
        auto stored = manager->getStoredOnlineLevels(key.c_str());
        if (stored && stored->count()) return show(stored);
        Notification::create("Cargando nivel...", NotificationIcon::Loading)->show();
        manager->m_levelManagerDelegate = this;
        manager->getOnlineLevels(search);
    }

    void loadLevelsFinished(CCArray* levels, char const*) override {
        this->finish();
        show(levels);
    }
    void loadLevelsFinished(CCArray* levels, char const* key, int) override {
        this->loadLevelsFinished(levels, key);
    }
    void loadLevelsFailed(char const*) override {
        this->finish();
        Notification::create("No se pudo cargar el nivel", NotificationIcon::Error)->show();
    }
    void loadLevelsFailed(char const* key, int) override {
        this->loadLevelsFailed(key);
    }
};

// Banner de un nivel: prueba cada fuente en orden (video, imagen, portada de YouTube).
class BannerNode : public CCNode {
    struct Source {
        std::string url;
        std::string file;
    };

    std::vector<Source> m_sources;
    size_t m_index = 0;
    async::TaskHolder<web::WebResponse> m_task;
    std::unique_ptr<VideoPlayer> m_player;
    Ref<CCTexture2D> m_texture;
    CCSprite* m_sprite = nullptr;
    std::vector<uint8_t> m_pixels;
    CCSize m_area;
    int m_width = 0;
    int m_height = 0;
    bool m_requested = false;
    bool m_ready = false;
    bool m_active = false;

    asp::fs::Path path() const {
        return Mod::get()->getSaveDir() / "banners" / m_sources[m_index].file;
    }

    bool isVideo() const {
        auto const& file = m_sources[m_index].file;
        return file.ends_with(".mp4") || file.ends_with(".webm");
    }

    void addSource(std::string const& url, std::string file) {
        // El nombre viene del servidor: no se aceptan rutas.
        if (file.empty() || file.find_first_of("/\\:?") != std::string::npos
            || file.find("..") != std::string::npos) return;
        m_sources.push_back({url, std::move(file)});
    }

    void addHosted(std::string const& name) {
        if (name.empty()) return;
        if (name.starts_with("https://")) {
            this->addSource(name, name.substr(name.find_last_of('/') + 1));
        }
        else this->addSource(fmt::format("{}/{}", FILES, name), name);
    }

    void cover(CCSprite* sprite) {
        auto size = sprite->getTexture()->getContentSize();
        float target = m_area.width / m_area.height;
        CCRect rect{0, 0, size.width, size.height};
        if (size.width / size.height > target) {
            rect.size.width = size.height * target;
            rect.origin.x = (size.width - rect.size.width) / 2;
        }
        else {
            rect.size.height = size.width / target;
            rect.origin.y = (size.height - rect.size.height) / 2;
        }
        sprite->setTextureRect(rect);
        sprite->setScale(m_area.width / rect.size.width);
        sprite->setPosition({m_area.width / 2, m_area.height / 2});
    }

    void replaceSprite(CCSprite* sprite) {
        if (m_sprite) m_sprite->removeFromParent();
        this->cover(sprite);
        this->addChild(sprite);
        m_sprite = sprite;
    }

    // Pasa a la siguiente fuente cuando la actual no sirve.
    void next() {
        m_player.reset();
        m_ready = false;
        m_requested = false;
        m_index++;
        // Se difiere para no lanzar una descarga desde la respuesta de otra.
        Loader::get()->queueInMainThread([self = Ref<BannerNode>(this)] {
            if (self->m_active) self->load();
        });
    }

    void start() {
        if (!m_ready || !m_active) return;
        if (this->isVideo()) {
            if (!m_player) {
                m_player = std::make_unique<VideoPlayer>(std::filesystem::path(this->path().native()));
            }
            return;
        }
        if (m_sprite) return;
        auto sprite = CCSprite::create(this->path().string().c_str());
        if (!sprite) return this->next();
        this->replaceSprite(sprite);
    }

    void load() {
        if (m_index >= m_sources.size()) return;
        if (!m_requested) {
            m_requested = true;
            if (this->path().exists()) m_ready = true;
            else {
                m_task.spawn(web::WebRequest().get(m_sources[m_index].url), [this](web::WebResponse res) {
                    if (!res.ok()) {
                        log::warn("Banner {}: HTTP {}", m_sources[m_index].url, res.code());
                        return this->next();
                    }
                    if (!utils::file::createDirectoryAll(Mod::get()->getSaveDir() / "banners")
                        || !res.into(this->path())) return this->next();
                    m_ready = true;
                    this->start();
                });
                return;
            }
        }
        this->start();
    }

    bool init(matjson::Value const& level, CCSize area) {
        if (!CCNode::init()) return false;
        m_area = area;
        auto banner = level["bannerUrl"].asString().unwrapOr("");
        this->addHosted(banner);
        this->addHosted(level["thumbnailUrl"].asString().unwrapOr(""));
        auto id = youtubeId(level["showcaseLink"].asString().unwrapOr(""));
        if (!id.empty()) {
            for (auto quality : {"maxresdefault", "hqdefault"}) {
                this->addSource(
                    fmt::format("https://i.ytimg.com/vi/{}/{}.jpg", id, quality),
                    fmt::format("yt_{}_{}.jpg", id, quality)
                );
            }
        }
        this->scheduleUpdate();
        return true;
    }

    void update(float) override {
        if (!m_player) return;
        if (auto error = m_player->error(); !error.empty()) {
            log::warn("Banner {}: {}", m_sources[m_index].file, error);
            return this->next();
        }
        if (!m_player->takeFrame(m_pixels, m_width, m_height)) return;

        if (!m_texture || m_texture->getPixelsWide() != static_cast<unsigned>(m_width)
            || m_texture->getPixelsHigh() != static_cast<unsigned>(m_height)) {
            auto texture = new CCTexture2D();
            float scale = CCDirector::get()->getContentScaleFactor();
            texture->initWithData(
                m_pixels.data(), kCCTexture2DPixelFormat_RGBA8888, m_width, m_height,
                {m_width / scale, m_height / scale}
            );
            m_texture = texture;
            texture->release();
            this->replaceSprite(CCSprite::createWithTexture(texture));
        }
        else {
            ccGLBindTexture2D(m_texture->getName());
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE, m_pixels.data());
        }
    }

public:
    static BannerNode* create(matjson::Value const& level, CCSize area) {
        auto ret = new BannerNode();
        if (ret->init(level, area)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    void setActive(bool active) {
        if (active == m_active) return;
        m_active = active;
        if (!active) {
            m_player.reset();
            return;
        }
        this->load();
    }
};

// Ventana con todos los datos de un nivel.
class DetailPopup : public Popup {
    matjson::Value m_entry;
    std::string m_creators;
    std::string m_tags;
    ScrollLayer* m_scroll = nullptr;
    std::vector<CCNode*> m_blocks;

    static constexpr float W = 380.f;

    CCNode* block(float height) {
        auto node = CCNode::create();
        node->setContentSize({W, height});
        m_blocks.push_back(node);
        return node;
    }

    void button(CCNode* parent, char const* text, CCPoint pos, std::function<void()> callback) {
        auto menu = ClippedMenu::create(m_scroll);
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(.55f);
        auto item = CCMenuItemExt::createSpriteExtra(sprite, [callback](auto) { callback(); });
        item->setPosition(pos);
        menu->addChild(item);
        parent->addChild(menu, 4);
    }

    // Recuadro con un titulo chico y un valor, como en la web.
    void field(CCNode* parent, float x, float width, std::string const& title, std::string const& value) {
        float height = parent->getContentHeight();
        addBox(parent, {x, height / 2}, {width, height}, {25, 25, 32}, 235, 1);
        auto caption = addLabel(parent, title, "chatFont.fnt", .45f, {x + 8.f, height - 10.f}, 0.f, width - 16.f);
        caption->setColor({160, 160, 175});
        addLabel(parent, value, "bigFont.fnt", .45f, {x + 8.f, 12.f}, 0.f, width - 16.f);
    }

    bool init(matjson::Value entry, std::string creators, std::string tags) {
        if (!Popup::init(420.f, 290.f)) return false;
        m_entry = std::move(entry);
        m_creators = std::move(creators);
        m_tags = std::move(tags);
        auto const& level = m_entry["level"];

        auto name = level["name"].asString().unwrapOr("?");
        this->setTitle(name);

        m_scroll = ScrollLayer::create(CCSize{W, 232.f});
        m_scroll->setPosition({210.f, 14.f + 116.f});
        m_scroll->setStealingTouches(true);
        m_mainLayer->addChild(m_scroll);

        auto showcase = level["showcaseLink"].asString().unwrapOr("");
        auto video = this->block(150.f);
        auto preview = BannerNode::create(level, {266.f, 150.f});
        preview->setPosition({(W - 266.f) / 2, 0.f});
        video->addChild(preview, 0);
        preview->setActive(true);
        if (!showcase.empty()) {
            auto menu = ClippedMenu::create(m_scroll);
            auto play = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
            play->setScale(.55f);
            auto item = CCMenuItemExt::createSpriteExtra(play, [showcase](auto) { openWeb(showcase); });
            item->setPosition({W / 2, 75.f});
            menu->addChild(item);
            video->addChild(menu, 4);
        }

        auto by = this->block(18.f);
        addLabel(by, "by " + m_creators, "chatFont.fnt", .65f, {W / 2, 9.f}, .5f, W - 10.f);

        float third = (W - 8.f) / 3;
        auto stats = this->block(40.f);
        this->field(stats, 0.f, third, "RANK", fmt::format("#{}", level["rank"].asInt().unwrapOr(0)));
        this->field(stats, third + 4.f, third, rateUnit(level),
            fmt::format("{:.0f} {}", level["fps"].asDouble().unwrapOr(0), rateUnit(level)));
        this->field(stats, (third + 4.f) * 2, third, "DURACION",
            lengthText(level["levelLength"].asDouble().unwrapOr(0)));

        auto levelId = level["levelId"].asString().unwrapOr("");
        auto idBlock = this->block(40.f);
        this->field(idBlock, 0.f, W, "ID DEL NIVEL", levelId.empty() ? "-" : levelId);
        if (!levelId.empty()) {
            this->button(idBlock, "Copiar", {W - 100.f, 20.f}, [levelId] {
                clipboard::write(levelId);
                Notification::create("ID copiada", NotificationIcon::Success)->show();
            });
            this->button(idBlock, "View", {W - 35.f, 20.f}, [levelId] { LevelOpener::get().open(levelId); });
        }

        auto page = this->block(28.f);
        auto link = fmt::format("{}/level/{}", SITE, level["id"].asInt().unwrapOr(0));
        this->button(page, "Copiar link", {W / 2 - 60.f, 14.f}, [link] {
            clipboard::write(link);
            Notification::create("Link copiado", NotificationIcon::Success)->show();
        });
        this->button(page, "Ver en la web", {W / 2 + 60.f, 14.f}, [link] { openWeb(link); });

        float half = (W - 4.f) / 2;
        auto versions = this->block(40.f);
        this->field(versions, 0.f, half, "POSIBLE EN", level["versionPossible"].asString().unwrapOr("-"));
        this->field(versions, half + 4.f, half, "PUBLICADO EN", level["versionPublished"].asString().unwrapOr("-"));

        auto dates = this->block(40.f);
        this->field(dates, 0.f, half, "CREADO", dateText(level["datePublished"].asString().unwrapOr("")));
        this->field(dates, half + 4.f, half, "AGREGADO", dateText(level["dateAdded"].asString().unwrapOr("")));

        if (!m_tags.empty()) {
            auto tagBlock = this->block(40.f);
            this->field(tagBlock, 0.f, W, "ETIQUETAS", m_tags);
        }

        auto nong = level["nongUrl"].asString().unwrapOr("");
        if (!nong.empty()) {
            auto nongBlock = this->block(40.f);
            this->field(nongBlock, 0.f, W, "NONG", level["songName"].asString().unwrapOr("Cancion del nivel"));
            this->button(nongBlock, "Abrir", {W - 40.f, 20.f}, [nong] { openWeb(nong); });
        }

        auto header = this->block(24.f);
        addLabel(header, "Runs y progreso", "goldFont.fnt", .6f, {4.f, 12.f}, 0.f, 220.f);
        bool uncleared = level["uncleared"].asBool().unwrapOr(false);
        auto status = addLabel(header, uncleared ? "Sin verificar" : "Verificado", "bigFont.fnt", .4f,
            {W - 6.f, 12.f}, 1.f, 120.f);
        status->setColor(uncleared ? ccColor3B{255, 140, 140} : ccColor3B{130, 255, 160});

        size_t records = 0;
        for (auto& record : m_entry["records"]) {
            records++;
            auto row = this->block(28.f);
            addBox(row, {0.f, 14.f}, {W, 28.f}, {25, 25, 32}, 235, 1);
            addLabel(row, record["player"].asString().unwrapOr("?"), "bigFont.fnt", .42f, {8.f, 14.f}, 0.f, 190.f);
            auto percent = addLabel(row, runText(record), "bigFont.fnt", .45f, {W - 66.f, 14.f}, 1.f, 100.f);
            percent->setColor({110, 255, 190});
            auto url = record["videoUrl"].asString().unwrapOr("");
            if (!url.empty()) this->button(row, "Ver", {W - 30.f, 14.f}, [url] { openWeb(url); });
        }
        if (!records) {
            auto none = this->block(20.f);
            addLabel(none, "Todavia no hay runs", "chatFont.fnt", .6f, {W / 2, 10.f}, .5f, W);
        }
        auto minimum = level["wrMinimum"].asString().unwrapOr("");
        if (!minimum.empty()) {
            auto wr = this->block(24.f);
            addLabel(wr, fmt::format("WR minimo requerido: {}%", minimum), "bigFont.fnt", .4f,
                {W / 2, 12.f}, .5f, W - 10.f);
        }

        // Apila los bloques de arriba hacia abajo.
        float total = 0.f;
        for (auto node : m_blocks) total += node->getContentHeight() + 4.f;
        float height = std::max(232.f, total);
        m_scroll->m_contentLayer->setContentSize({W, height});
        float y = height;
        for (auto node : m_blocks) {
            y -= node->getContentHeight();
            node->setPosition({0.f, y});
            m_scroll->m_contentLayer->addChild(node);
            y -= 4.f;
        }
        m_scroll->scrollToTop();
        handleTouchPriority(this);
        return true;
    }

public:
    static DetailPopup* create(matjson::Value entry, std::string creators, std::string tags) {
        auto ret = new DetailPopup();
        if (ret->init(std::move(entry), std::move(creators), std::move(tags))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class ListPopup : public Popup {
    struct Row {
        CCNode* node;
        BannerNode* banner;
        CCLayerGradient* shade;
        CCNode* border;
    };

    async::TaskHolder<web::WebResponse> m_levelsTask;
    async::TaskHolder<web::WebResponse> m_creatorsTask;
    async::TaskHolder<web::WebResponse> m_tagsTask;
    ScrollLayer* m_scroll = nullptr;
    TextInput* m_search = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_pageLabel = nullptr;
    Ref<DetailPopup> m_detail;
    std::vector<Row> m_rows;
    std::unordered_map<int, std::string> m_creators;
    std::unordered_map<int, Tag> m_tags;
    matjson::Value m_levels;
    std::string m_query;
    int m_page = 1;
    int m_totalPages = 1;

    bool init() {
        if (!Popup::init(450.f, 290.f)) return false;
        this->setTitle("Impossible Levels List");

        m_search = TextInput::create(280.f, "Buscar nivel");
        m_search->setCommonFilter(CommonFilter::Any);
        m_mainLayer->addChildAtPosition(m_search, Anchor::Top, {-30.f, -46.f});

        this->addButton("Buscar", Anchor::Top, {145.f, -46.f}, [this] {
            m_query = m_search->getString();
            m_page = 1;
            this->load();
        });
        this->addButton("<", Anchor::Bottom, {-60.f, 18.f}, [this] {
            if (m_page > 1) { m_page--; this->load(); }
        });
        this->addButton(">", Anchor::Bottom, {60.f, 18.f}, [this] {
            if (m_page < m_totalPages) { m_page++; this->load(); }
        });

        m_pageLabel = CCLabelBMFont::create("", "goldFont.fnt");
        m_pageLabel->setScale(.5f);
        m_mainLayer->addChildAtPosition(m_pageLabel, Anchor::Bottom, {0.f, 18.f});

        m_scroll = ScrollLayer::create(CCSize{VIEW_W, VIEW_H});
        // El ancla del ScrollLayer de Geode esta en su centro.
        m_scroll->setPosition({450.f / 2, 34.f + VIEW_H / 2});
        // Arrastrar sobre una fila desplaza la lista en vez de tocarla.
        m_scroll->setStealingTouches(true);
        m_mainLayer->addChild(m_scroll);

        m_status = CCLabelBMFont::create("", "bigFont.fnt");
        m_status->setScale(.45f);
        m_mainLayer->addChildAtPosition(m_status, Anchor::Center, {0.f, -10.f}, false);
        m_status->setZOrder(10);

        this->loadNames();
        this->load();
        this->scheduleUpdate();
        return true;
    }

    template <class F>
    void addButton(char const* text, Anchor anchor, CCPoint offset, F callback) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [callback](auto) { callback(); });
        m_buttonMenu->addChildAtPosition(button, anchor, offset);
    }

    void loadNames() {
        auto creators = fmt::format("{}/Creators?includeHidden=true&listType=ILL", API);
        m_creatorsTask.spawn(web::WebRequest().get(creators), [this](web::WebResponse res) {
            if (!res.ok()) return;
            auto json = res.json();
            if (!json) return;
            for (auto& creator : json.unwrap()) {
                m_creators[creator["id"].asInt().unwrapOr(0)] = creator["name"].asString().unwrapOr("?");
            }
            if (!m_rows.empty()) this->build();
        });
        auto tags = fmt::format("{}/Tags?listType=ILL", API);
        m_tagsTask.spawn(web::WebRequest().get(tags), [this](web::WebResponse res) {
            if (!res.ok()) return;
            auto json = res.json();
            if (!json) return;
            for (auto& tag : json.unwrap()) {
                m_tags[tag["id"].asInt().unwrapOr(0)] = {
                    tag["name"].asString().unwrapOr("?"),
                    tag["isDifficulty"].asBool().unwrapOr(false)
                };
            }
            if (!m_rows.empty()) this->build();
        });
    }

    void load() {
        this->clearRows();
        m_status->setString("Cargando...");
        auto url = fmt::format(
            "{}/Levels/details?showHidden=false&page={}&pageSize={}&searchMode=name"
            "&visibilityFilter=visible&sortBy=rank&sortDirection=asc&listType=ILL",
            API, m_page, PAGE_SIZE
        );
        if (!m_query.empty()) url += "&search=" + encode(m_query);

        m_levelsTask.spawn(web::WebRequest().get(url), [this](web::WebResponse res) {
            if (!res.ok()) {
                m_status->setString(fmt::format("Error {}", res.code()).c_str());
                return;
            }
            auto json = res.json();
            if (!json) {
                m_status->setString("Respuesta invalida");
                return;
            }
            auto body = json.unwrap();
            m_levels = body["data"];
            m_totalPages = std::max<int>(1, body["totalPages"].asInt().unwrapOr(1));
            this->build();
        });
    }

    void clearRows() {
        m_rows.clear();
        m_scroll->m_contentLayer->removeAllChildren();
    }

    std::string creatorsOf(matjson::Value& entry) {
        std::string names;
        for (auto& id : entry["creatorIds"]) {
            auto found = m_creators.find(id.asInt().unwrapOr(0));
            if (found == m_creators.end()) continue;
            if (!names.empty()) names += ", ";
            names += found->second;
        }
        if (names.empty()) names = entry["level"]["uploader"].asString().unwrapOr("?");
        return names;
    }

    std::string tagsOf(matjson::Value& entry) {
        std::string names;
        for (auto& id : entry["tagIds"]) {
            auto found = m_tags.find(id.asInt().unwrapOr(0));
            if (found == m_tags.end()) continue;
            if (!names.empty()) names += ", ";
            names += found->second.name;
        }
        return names;
    }

    // Texto del record mas alto: "WR: 1.6% - jugador".
    std::string worldRecord(matjson::Value& entry) {
        double best = 0;
        std::string text;
        for (auto& record : entry["records"]) {
            double run = record["runLength"].asDouble().unwrapOr(0);
            if (run <= best) continue;
            best = run;
            text = fmt::format("WR: {} - {}", runText(record), record["player"].asString().unwrapOr("?"));
        }
        return text;
    }

    CCNode* makeBorder() {
        auto border = CCNode::create();
        auto side = [border](float x, float y, float w, float h) {
            auto line = CCLayerColor::create({190, 170, 255, 255}, w, h);
            line->setPosition({x, y});
            border->addChild(line);
        };
        side(0.f, 0.f, ROW_W, 1.5f);
        side(0.f, ROW_H - 1.5f, ROW_W, 1.5f);
        side(0.f, 0.f, 1.5f, ROW_H);
        side(ROW_W - 1.5f, 0.f, 1.5f, ROW_H);
        border->setVisible(false);
        return border;
    }

    void addRow(matjson::Value& entry, size_t index, float height) {
        auto const& level = entry["level"];
        auto row = CCNode::create();
        row->setContentSize({ROW_W, ROW_H});
        row->setAnchorPoint({.5f, .5f});
        row->setPosition({VIEW_W / 2, height - index * (ROW_H + GAP) - ROW_H / 2 - GAP / 2});

        row->addChild(CCLayerColor::create({20, 20, 28, 255}, ROW_W, ROW_H), -1);
        auto banner = BannerNode::create(level, {ROW_W, ROW_H});
        row->addChild(banner, 0);
        auto shade = CCLayerGradient::create({0, 0, 0, 215}, {0, 0, 0, 90}, {1.f, 0.f});
        shade->setContentSize({ROW_W, ROW_H});
        row->addChild(shade, 1);
        auto border = this->makeBorder();
        row->addChild(border, 5);

        addBox(row, {6.f, ROW_H / 2}, {42.f, 30.f}, {10, 10, 15}, 220);
        addLabel(row, fmt::format("#{}", level["rank"].asInt().unwrapOr(0)), "bigFont.fnt", .5f,
            {27.f, ROW_H / 2}, .5f, 36.f);

        auto name = addLabel(row, level["name"].asString().unwrapOr("?"), "bigFont.fnt", .52f,
            {56.f, 56.f}, 0.f, 150.f);
        auto record = this->worldRecord(entry);
        if (!record.empty()) {
            float x = 56.f + name->getScaledContentSize().width + 6.f;
            addChip(row, record, {110, 60, 170}, {x, 56.f}, 318.f - x);
        }
        addLabel(row, "by " + this->creatorsOf(entry), "chatFont.fnt", .55f, {56.f, 37.f}, 0.f, 255.f);

        float x = 56.f;
        for (auto& id : entry["tagIds"]) {
            auto found = m_tags.find(id.asInt().unwrapOr(0));
            if (found == m_tags.end()) continue;
            ccColor3B color = found->second.difficulty ? ccColor3B{150, 110, 30} : ccColor3B{75, 70, 200};
            float width = addChip(row, found->second.name, color, {x, 15.f}, 316.f - x);
            if (width <= 0.f) break;
            x += width + 3.f;
        }

        auto unit = rateUnit(level);
        addLabel(row, fmt::format("{:.0f} {}", level["fps"].asDouble().unwrapOr(0), unit), "bigFont.fnt", .42f,
            {357.f, 55.f}, 1.f, 75.f);
        addLabel(row, lengthText(level["levelLength"].asDouble().unwrapOr(0)), "bigFont.fnt", .32f,
            {357.f, 37.f}, 1.f, 75.f);
        auto points = addLabel(row, fmt::format("{:.2f} pts", level["levelPoints"].asDouble().unwrapOr(0)),
            "bigFont.fnt", .3f, {357.f, 20.f}, 1.f, 75.f);
        points->setColor({110, 255, 160});

        auto menu = ClippedMenu::create(m_scroll);
        row->addChild(menu, 4);

        // El boton View va primero para que gane sobre el toque de toda la fila.
        auto view = ButtonSprite::create("View", "bigFont.fnt", "GJ_button_01.png", .8f);
        view->setScale(.5f);
        auto viewItem = CCMenuItemExt::createSpriteExtra(view,
            [id = level["levelId"].asString().unwrapOr("")](auto) {
                LevelOpener::get().open(id);
            });
        viewItem->setPosition({385.f, ROW_H / 2});
        menu->addChild(viewItem);

        auto area = CCNode::create();
        area->setContentSize({ROW_W, ROW_H});
        auto openItem = CCMenuItemExt::createSpriteExtra(area, [this, index](auto) {
            this->openDetail(index);
        });
        openItem->setPosition({ROW_W / 2, ROW_H / 2});
        openItem->m_scaleMultiplier = 1.f;
        menu->addChild(openItem);

        m_scroll->m_contentLayer->addChild(row);
        m_rows.push_back({row, banner, shade, border});
    }

    void openDetail(size_t index) {
        if (!m_levels.isArray() || index >= m_levels.size()) return;
        size_t current = 0;
        for (auto& entry : m_levels) {
            if (current++ != index) continue;
            m_detail = DetailPopup::create(entry, this->creatorsOf(entry), this->tagsOf(entry));
            m_detail->show();
            return;
        }
    }

    void build() {
        this->clearRows();
        size_t count = m_levels.isArray() ? m_levels.size() : 0;
        m_status->setString(count ? "" : "Sin resultados");
        m_pageLabel->setString(fmt::format("{} / {}", m_page, m_totalPages).c_str());

        float height = std::max(VIEW_H, count * (ROW_H + GAP));
        m_scroll->m_contentLayer->setContentSize({VIEW_W, height});

        size_t index = 0;
        for (auto& entry : m_levels) this->addRow(entry, index++, height);
        m_scroll->scrollToTop();
        handleTouchPriority(this);
    }

    // Solo las filas a la vista se reproducen; en PC, la que esta bajo el mouse se resalta.
    void update(float dt) override {
        float offset = m_scroll->m_contentLayer->getPositionY();
        bool covered = m_detail && m_detail->getParent();
#ifdef GEODE_IS_DESKTOP
        auto mouse = getMousePos();
        auto inScroll = m_scroll->convertToNodeSpace(mouse);
        bool inView = !covered && inScroll.x >= 0.f && inScroll.x <= VIEW_W
            && inScroll.y >= 0.f && inScroll.y <= VIEW_H;
#endif

        for (auto& row : m_rows) {
            float y = row.node->getPositionY() + offset;
            bool visible = y + ROW_H / 2 > 0.f && y - ROW_H / 2 < VIEW_H;
            row.node->setVisible(visible);
            row.banner->setActive(visible && !covered);

#ifdef GEODE_IS_DESKTOP
            auto local = row.node->convertToNodeSpace(mouse);
            bool hover = visible && inView && local.x >= 0.f && local.x <= ROW_W && local.y >= 0.f && local.y <= ROW_H;
            float target = hover ? 1.02f : 1.f;
            float scale = row.node->getScale();
            row.node->setScale(scale + (target - scale) * std::min(1.f, dt * 14.f));
            row.shade->setStartOpacity(hover ? 160 : 215);
            row.shade->setEndOpacity(hover ? 20 : 90);
            row.border->setVisible(hover);
#endif
        }
    }

public:
    static ListPopup* create() {
        auto ret = new ListPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// Boton en la columna derecha de la pantalla de busqueda.
class $modify(ImpossibleSearchLayer, LevelSearchLayer) {
    bool init(int type) {
        if (!LevelSearchLayer::init(type)) return false;
        auto menu = this->getChildByID("other-filter-menu");
        if (!menu) return true;

        auto sprite = CircleButtonSprite::create(CCLabelBMFont::create("ILL", "bigFont.fnt"));
        if (auto lists = menu->getChildByID("lists-button")) {
            sprite->setScale(lists->getScaledContentSize().height / sprite->getContentSize().height);
        }
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            ListPopup::create()->show();
        });
        button->setID("list-button"_spr);
        menu->addChild(button);
        menu->updateLayout();
        return true;
    }
};
