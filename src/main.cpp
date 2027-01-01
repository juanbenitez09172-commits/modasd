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
#include <algorithm>
#include <unordered_map>
#include "video.hpp"

using namespace geode::prelude;

namespace {
    constexpr char const* API = "https://api.impossiblelevels.com/api";
    constexpr char const* FILES = "https://static.impossiblelevels.com";
    constexpr char const* SITE = "https://impossiblelevels.com";
    constexpr float VIEW_W = 460.f;
    constexpr float ROW_W = 450.f;
    constexpr float TOP_BAR = 80.f;
    constexpr float BOTTOM_BAR = 36.f;
    constexpr float INFO_X = 240.f;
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

// Fondo a pantalla completa: degradado oscuro con cuadrados que suben despacio.
class BackgroundNode : public CCNode {
    std::vector<std::pair<CCNode*, float>> m_squares;

    bool setup(CCSize size) {
        if (!CCNode::init()) return false;
        this->setContentSize(size);
        auto gradient = CCLayerGradient::create({8, 9, 22, 255}, {38, 22, 72, 255}, {0.f, 1.f});
        gradient->setContentSize(size);
        this->addChild(gradient);

        for (int i = 0; i < 28; i++) {
            float side = 6.f + (i * 7) % 19;
            auto square = CCLayerColor::create(
                i % 3 == 0 ? ccColor4B{90, 190, 255, 28} : ccColor4B{170, 120, 255, 30}, side, side
            );
            square->ignoreAnchorPointForPosition(false);
            square->setAnchorPoint({.5f, .5f});
            square->setPosition({std::fmod(i * 97.f + 23.f, size.width), std::fmod(i * 53.f + 11.f, size.height)});
            square->setRotation((i * 29) % 90);
            this->addChild(square);
            m_squares.push_back({square, 9.f + (i * 5) % 11});
        }
        this->scheduleUpdate();
        return true;
    }

    void update(float dt) override {
        float top = this->getContentHeight() + 20.f;
        for (auto& [square, speed] : m_squares) {
            float y = square->getPositionY() + speed * dt;
            square->setPositionY(y > top ? -20.f : y);
            square->setRotation(square->getRotation() + speed * dt);
        }
    }

public:
    static BackgroundNode* create(CCSize size) {
        auto ret = new BackgroundNode();
        if (ret->setup(size)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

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

    bool init(matjson::Value const& level, CCSize area, bool preview) {
        if (!CCNode::init()) return false;
        m_area = area;
        auto id = youtubeId(level["showcaseLink"].asString().unwrapOr(""));
        if (!id.empty()) {
            for (auto quality : {"maxresdefault", "hqdefault"}) {
                this->addSource(
                    fmt::format("https://i.ytimg.com/vi/{}/{}.jpg", id, quality),
                    fmt::format("yt_{}_{}.jpg", id, quality)
                );
            }
        }
        // En la lista va primero el banner; en la vista previa, la portada.
        auto yt = m_sources.size();
        this->addHosted(level["bannerUrl"].asString().unwrapOr(""));
        this->addHosted(level["thumbnailUrl"].asString().unwrapOr(""));
        if (!preview) std::rotate(m_sources.begin(), m_sources.begin() + yt, m_sources.end());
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
            // El tamano va en PIXELES: getContentSize() ya lo divide por la
            // escala. Dividirlo aca mostraba solo una esquina agrandada.
            texture->initWithData(
                m_pixels.data(), kCCTexture2DPixelFormat_RGBA8888, m_width, m_height,
                {static_cast<float>(m_width), static_cast<float>(m_height)}
            );
            m_texture = texture;
            texture->release();
            this->replaceSprite(CCSprite::createWithTexture(texture));
        }
        else {
            ccGLBindTexture2D(m_texture->getName());
            // Otras texturas cambian la alineacion; con 1 sirve cualquier ancho.
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE, m_pixels.data());
        }
    }

public:
    static BannerNode* create(matjson::Value const& level, CCSize area, bool preview = false) {
        auto ret = new BannerNode();
        if (ret->init(level, area, preview)) {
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

// Panel que se despliega debajo de una fila: video a la izquierda, datos a la derecha.
class InfoPanel : public CCNode {
    CCNode* m_clip = nullptr;
    ClippedMenu* m_menu = nullptr;
    BannerNode* m_preview = nullptr;

    void button(char const* text, CCPoint pos, std::function<void()> callback) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(.4f);
        auto item = CCMenuItemExt::createSpriteExtra(sprite, [callback](auto) { callback(); });
        item->setPosition(pos);
        m_menu->addChild(item);
    }

    // Parte una lista de nombres en renglones.
    static std::vector<std::string> wrap(std::string const& text, size_t limit) {
        std::vector<std::string> lines{""};
        size_t start = 0;
        while (start < text.size()) {
            auto space = text.find(' ', start);
            auto word = text.substr(start, space == std::string::npos ? space : space - start);
            if (!lines.back().empty() && lines.back().size() + word.size() + 1 > limit) lines.push_back("");
            if (!lines.back().empty()) lines.back() += ' ';
            lines.back() += word;
            if (space == std::string::npos) break;
            start = space + 1;
        }
        return lines;
    }

    bool setup(matjson::Value entry, std::string const& creators, CCNode* clip) {
        if (!CCNode::init()) return false;
        m_clip = clip;
        auto const& level = entry["level"];

        // Renglones de la columna derecha, medidos desde arriba.
        struct Line {
            std::string title;
            std::string value;
        };
        std::vector<Line> lines;
        auto names = wrap(creators, 30);
        for (size_t i = 0; i < names.size(); i++) lines.push_back({i ? "" : "Creadores", names[i]});
        lines.push_back({"Publicado por", level["uploader"].asString().unwrapOr("-")});
        lines.push_back({"Duracion", lengthText(level["levelLength"].asDouble().unwrapOr(0))});
        lines.push_back({rateUnit(level), fmt::format("{:.0f}", level["fps"].asDouble().unwrapOr(0))});
        lines.push_back({"Posible en", level["versionPossible"].asString().unwrapOr("-")});
        lines.push_back({"Publicado en", level["versionPublished"].asString().unwrapOr("-")});
        lines.push_back({"Creado", dateText(level["datePublished"].asString().unwrapOr(""))});
        lines.push_back({"Agregado", dateText(level["dateAdded"].asString().unwrapOr(""))});

        auto nong = level["nongUrl"].asString().unwrapOr("");
        size_t records = entry["records"].size();

        float infoHeight = 26.f + 38.f + lines.size() * 14.f + (nong.empty() ? 0.f : 20.f) + 6.f;
        float leftHeight = 8.f + 127.f + 24.f + std::max<size_t>(records, 1) * 17.f + 22.f;
        float height = std::max(infoHeight, leftHeight);
        this->setContentSize({ROW_W, height});

        addBox(this, {0.f, height / 2}, {ROW_W, height}, {18, 18, 30}, 248, 0);
        addBox(this, {INFO_X, height / 2}, {ROW_W - INFO_X - 6.f, height - 12.f}, {38, 38, 52}, 255, 1);

        m_menu = ClippedMenu::create(m_clip);
        this->addChild(m_menu, 5);

        // Izquierda: portada con boton de play.
        auto showcase = level["showcaseLink"].asString().unwrapOr("");
        m_preview = BannerNode::create(level, {226.f, 127.f}, true);
        m_preview->setPosition({7.f, height - 8.f - 127.f});
        this->addChild(m_preview, 2);
        if (!showcase.empty()) {
            auto play = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
            play->setScale(.45f);
            auto item = CCMenuItemExt::createSpriteExtra(play, [showcase](auto) { openWeb(showcase); });
            item->setPosition({120.f, height - 8.f - 63.5f});
            m_menu->addChild(item);
        }

        // Izquierda abajo: runs.
        float y = height - 8.f - 127.f - 13.f;
        addLabel(this, "Runs y progreso", "goldFont.fnt", .45f, {10.f, y}, 0.f, 140.f);
        bool uncleared = level["uncleared"].asBool().unwrapOr(false);
        auto status = addLabel(this, uncleared ? "Sin verificar" : "Verificado", "bigFont.fnt", .3f,
            {232.f, y}, 1.f, 75.f);
        status->setColor(uncleared ? ccColor3B{255, 140, 140} : ccColor3B{130, 255, 160});
        y -= 19.f;
        for (auto& record : entry["records"]) {
            addLabel(this, record["player"].asString().unwrapOr("?"), "chatFont.fnt", .55f, {10.f, y}, 0.f, 110.f);
            auto percent = addLabel(this, runText(record), "bigFont.fnt", .32f, {190.f, y}, 1.f, 65.f);
            percent->setColor({110, 255, 190});
            auto url = record["videoUrl"].asString().unwrapOr("");
            if (!url.empty()) this->button("Ver", {215.f, y}, [url] { openWeb(url); });
            y -= 17.f;
        }
        if (!records) {
            addLabel(this, "Todavia no hay runs", "chatFont.fnt", .55f, {10.f, y}, 0.f, 200.f);
            y -= 17.f;
        }
        auto minimum = level["wrMinimum"].asString().unwrapOr("");
        if (!minimum.empty()) {
            addLabel(this, fmt::format("WR minimo requerido: {}%", minimum), "chatFont.fnt", .55f,
                {10.f, y - 2.f}, 0.f, 220.f);
        }

        // Derecha: informacion del nivel.
        float left = INFO_X + 8.f;
        float right = ROW_W - 14.f;
        y = height - 18.f;
        addLabel(this, "Informacion del nivel", "bigFont.fnt", .35f, {left, y}, 0.f, 185.f);
        y -= 21.f;

        auto levelId = level["levelId"].asString().unwrapOr("");
        addLabel(this, "ID del nivel", "chatFont.fnt", .5f, {left, y}, 0.f, 70.f)->setColor({165, 165, 180});
        auto idLabel = addLabel(this, levelId.empty() ? "-" : levelId, "chatFont.fnt", .6f,
            {left + 72.f, y}, 0.f, 75.f);
        idLabel->setColor({120, 180, 255});
        if (!levelId.empty()) {
            this->button("Copiar", {right - 18.f, y}, [levelId] {
                clipboard::write(levelId);
                Notification::create("ID copiada", NotificationIcon::Success)->show();
            });
        }
        y -= 19.f;

        auto link = fmt::format("{}/level/{}", SITE, level["id"].asInt().unwrapOr(0));
        addLabel(this, "Pagina", "chatFont.fnt", .5f, {left, y}, 0.f, 60.f)->setColor({165, 165, 180});
        this->button("Copiar link", {left + 100.f, y}, [link] {
            clipboard::write(link);
            Notification::create("Link copiado", NotificationIcon::Success)->show();
        });
        this->button("Web", {right - 18.f, y}, [link] { openWeb(link); });
        y -= 18.f;

        for (auto const& line : lines) {
            if (!line.title.empty()) {
                addLabel(this, line.title, "chatFont.fnt", .5f, {left, y}, 0.f, 68.f)->setColor({165, 165, 180});
            }
            addLabel(this, line.value, "chatFont.fnt", .5f, {left + 72.f, y}, 0.f, right - left - 72.f);
            y -= 14.f;
        }
        if (!nong.empty()) {
            addLabel(this, "NONG", "chatFont.fnt", .5f, {left, y - 3.f}, 0.f, 68.f)->setColor({165, 165, 180});
            this->button("Abrir cancion", {left + 118.f, y - 3.f}, [nong] { openWeb(nong); });
        }
        return true;
    }

public:
    static InfoPanel* create(matjson::Value entry, std::string const& creators, CCNode* clip) {
        auto ret = new InfoPanel();
        if (ret->setup(std::move(entry), creators, clip)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    void setActive(bool active) {
        m_preview->setActive(active);
    }
};

class ListPopup : public Popup {
    struct Row {
        CCNode* node;
        BannerNode* banner;
        CCLayerGradient* shade;
        CCNode* border;
        CCLabelBMFont* more;
        Ref<InfoPanel> panel;
    };

    async::TaskHolder<web::WebResponse> m_levelsTask;
    async::TaskHolder<web::WebResponse> m_creatorsTask;
    async::TaskHolder<web::WebResponse> m_tagsTask;
    ScrollLayer* m_scroll = nullptr;
    TextInput* m_search = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_pageLabel = nullptr;
    int m_open = -1;
    std::vector<Row> m_rows;
    std::unordered_map<int, std::string> m_creators;
    std::unordered_map<int, Tag> m_tags;
    matjson::Value m_levels;
    std::string m_query;
    int m_page = 1;
    int m_totalPages = 1;
    float m_viewH = 200.f;

    bool init() {
        auto win = CCDirector::get()->getWinSize();
        if (!Popup::init(win.width, win.height)) return false;
        m_bgSprite->setVisible(false);
        m_mainLayer->addChild(BackgroundNode::create(win), -1);
        m_viewH = win.height - TOP_BAR - BOTTOM_BAR;

        this->setTitle("Impossible Levels List", "goldFont.fnt", .85f, 20.f);
        m_closeBtn->setPosition({24.f, win.height - 24.f});

        m_search = TextInput::create(280.f, "Buscar nivel");
        m_search->setCommonFilter(CommonFilter::Any);
        m_mainLayer->addChildAtPosition(m_search, Anchor::Top, {-35.f, -57.f});

        this->addButton("Buscar", Anchor::Top, {145.f, -57.f}, [this] {
            m_query = m_search->getString();
            m_page = 1;
            this->load();
        });
        // Flecha simple: una pagina. Flecha doble: primera o ultima.
        this->addArrow("GJ_arrow_01_001.png", false, false, -55.f, [this] { this->goTo(m_page - 1); });
        this->addArrow("GJ_arrow_01_001.png", true, false, 55.f, [this] { this->goTo(m_page + 1); });
        this->addArrow("GJ_arrow_03_001.png", false, true, -100.f, [this] { this->goTo(1); });
        this->addArrow("GJ_arrow_03_001.png", true, true, 100.f, [this] { this->goTo(m_totalPages); });

        m_pageLabel = CCLabelBMFont::create("", "goldFont.fnt");
        m_pageLabel->setScale(.5f);
        m_mainLayer->addChildAtPosition(m_pageLabel, Anchor::Bottom, {0.f, 18.f});

        m_scroll = ScrollLayer::create(CCSize{VIEW_W, m_viewH});
        // El ancla del ScrollLayer de Geode esta en su centro.
        m_scroll->setPosition({win.width / 2, BOTTOM_BAR + m_viewH / 2});
        // En pantallas angostas se achica para que entre.
        m_scroll->setScale(std::min(1.f, (win.width - 10.f) / VIEW_W));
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

    template <class F>
    void addArrow(char const* frame, bool right, bool twice, float x, F callback) {
        auto icon = CCSprite::create();
        icon->setCascadeColorEnabled(true);
        icon->setCascadeOpacityEnabled(true);
        auto size = CCSprite::createWithSpriteFrameName(frame)->getContentSize();
        icon->setContentSize(size + CCSize{twice ? 20.f : 0.f, 0.f});
        for (int i = 0; i < (twice ? 2 : 1); i++) {
            auto arrow = CCSprite::createWithSpriteFrameName(frame);
            arrow->setFlipX(right);
            arrow->setPosition({size.width / 2 + i * 20.f, size.height / 2});
            icon->addChild(arrow);
        }
        icon->setScale(.45f);
        auto button = CCMenuItemExt::createSpriteExtra(icon, [callback](auto) { callback(); });
        m_buttonMenu->addChildAtPosition(button, Anchor::Bottom, {x, 18.f});
    }

    void goTo(int page) {
        page = std::clamp(page, 1, m_totalPages);
        if (page == m_page) return;
        m_page = page;
        this->load();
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
        m_open = -1;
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
            {56.f, 56.f}, 0.f, 180.f);
        auto record = this->worldRecord(entry);
        if (!record.empty()) {
            float x = 56.f + name->getScaledContentSize().width + 6.f;
            addChip(row, record, {110, 60, 170}, {x, 56.f}, 358.f - x);
        }
        addLabel(row, "by " + this->creatorsOf(entry), "chatFont.fnt", .55f, {56.f, 37.f}, 0.f, 295.f);

        float x = 56.f;
        for (auto& id : entry["tagIds"]) {
            auto found = m_tags.find(id.asInt().unwrapOr(0));
            if (found == m_tags.end()) continue;
            ccColor3B color = found->second.difficulty ? ccColor3B{150, 110, 30} : ccColor3B{75, 70, 200};
            float width = addChip(row, found->second.name, color, {x, 15.f}, 356.f - x);
            if (width <= 0.f) break;
            x += width + 3.f;
        }

        auto unit = rateUnit(level);
        addLabel(row, fmt::format("{:.0f} {}", level["fps"].asDouble().unwrapOr(0), unit), "bigFont.fnt", .42f,
            {397.f, 55.f}, 1.f, 75.f);
        addLabel(row, lengthText(level["levelLength"].asDouble().unwrapOr(0)), "bigFont.fnt", .32f,
            {397.f, 37.f}, 1.f, 75.f);
        auto points = addLabel(row, fmt::format("{:.2f} pts", level["levelPoints"].asDouble().unwrapOr(0)),
            "bigFont.fnt", .3f, {397.f, 20.f}, 1.f, 75.f);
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
        viewItem->setPosition({425.f, ROW_H / 2});
        menu->addChild(viewItem);

        auto area = CCNode::create();
        area->setContentSize({ROW_W, ROW_H});
        auto openItem = CCMenuItemExt::createSpriteExtra(area, [this, index](auto) {
            this->toggle(index);
        });
        openItem->setPosition({ROW_W / 2, ROW_H / 2});
        openItem->m_scaleMultiplier = 1.f;
        menu->addChild(openItem);

        auto more = addLabel(row, "Ver mas", "chatFont.fnt", .45f, {ROW_W - 8.f, 9.f}, 1.f, 60.f);
        more->setColor({190, 190, 210});

        m_scroll->m_contentLayer->addChild(row);
        m_rows.push_back({row, banner, shade, border, more, nullptr});
    }

    // Acomoda filas y panel abierto; devuelve el alto total del contenido.
    float layoutRows() {
        float total = GAP;
        for (auto& row : m_rows) {
            total += ROW_H + GAP;
            if (row.panel) total += row.panel->getContentHeight() + GAP;
        }
        float height = std::max(m_viewH, total);
        m_scroll->m_contentLayer->setContentSize({VIEW_W, height});

        float top = height - GAP / 2;
        for (auto& row : m_rows) {
            row.node->setPosition({VIEW_W / 2, top - ROW_H / 2});
            top -= ROW_H + GAP;
            if (row.panel) {
                top -= row.panel->getContentHeight();
                row.panel->setPosition({(VIEW_W - ROW_W) / 2, top + 2.f});
                top -= GAP;
            }
        }
        return height;
    }

    void setPanel(size_t index, bool open) {
        auto& row = m_rows[index];
        if (row.panel) {
            row.panel->removeFromParent();
            row.panel = nullptr;
        }
        if (open) {
            size_t current = 0;
            for (auto& entry : m_levels) {
                if (current++ != index) continue;
                row.panel = InfoPanel::create(entry, this->creatorsOf(entry), m_scroll);
                m_scroll->m_contentLayer->addChild(row.panel);
                break;
            }
        }
        row.more->setString(open ? "Ver menos" : "Ver mas");
    }

    // Abre o cierra una fila sin que salte de lugar.
    void toggle(size_t index) {
        if (index >= m_rows.size()) return;
        auto content = m_scroll->m_contentLayer;
        float onScreen = m_rows[index].node->getPositionY() + content->getPositionY();

        bool open = m_open != static_cast<int>(index);
        if (m_open >= 0 && m_open < static_cast<int>(m_rows.size())) this->setPanel(m_open, false);
        m_open = open ? static_cast<int>(index) : -1;
        if (open) this->setPanel(index, true);

        float height = this->layoutRows();
        float y = onScreen - m_rows[index].node->getPositionY();
        // Al abrir, sube la fila para que se vea el panel.
        if (open) y = m_viewH - ROW_H / 2 - GAP / 2 - m_rows[index].node->getPositionY();
        content->setPositionY(std::clamp(y, m_viewH - height, 0.f));
        handleTouchPriority(this);
    }

    void build() {
        int open = m_open;
        this->clearRows();
        size_t count = m_levels.isArray() ? m_levels.size() : 0;
        m_status->setString(count ? "" : "Sin resultados");
        m_pageLabel->setString(fmt::format("{} / {}", m_page, m_totalPages).c_str());

        size_t index = 0;
        for (auto& entry : m_levels) this->addRow(entry, index++, 0.f);
        m_open = open >= 0 && open < static_cast<int>(m_rows.size()) ? open : -1;
        if (m_open >= 0) this->setPanel(m_open, true);
        this->layoutRows();
        m_scroll->scrollToTop();
        handleTouchPriority(this);
    }

    // Solo las filas a la vista se reproducen; en PC, la que esta bajo el mouse se resalta.
    void update(float dt) override {
        float offset = m_scroll->m_contentLayer->getPositionY();
#ifdef GEODE_IS_DESKTOP
        auto mouse = getMousePos();
        auto inScroll = m_scroll->convertToNodeSpace(mouse);
        bool inView = inScroll.x >= 0.f && inScroll.x <= VIEW_W
            && inScroll.y >= 0.f && inScroll.y <= m_viewH;
#endif

        for (auto& row : m_rows) {
            float y = row.node->getPositionY() + offset;
            bool visible = y + ROW_H / 2 > 0.f && y - ROW_H / 2 < m_viewH;
            row.node->setVisible(visible);
            row.banner->setActive(visible);
            if (row.panel) {
                float bottom = row.panel->getPositionY() + offset;
                bool shown = bottom + row.panel->getContentHeight() > 0.f && bottom < m_viewH;
                row.panel->setVisible(shown);
                row.panel->setActive(shown);
            }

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
