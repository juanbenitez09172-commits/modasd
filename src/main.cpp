#include <Geode/Geode.hpp>
#include <Geode/binding/GJSearchObject.hpp>
#include <Geode/binding/LevelBrowserLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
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
    constexpr float ROW_W = 420.f;
    constexpr float ROW_H = 58.f;
    constexpr float GAP = 4.f;
    constexpr float VIEW_H = 208.f;
    constexpr int PAGE_SIZE = 25;

    std::string encode(std::string const& text) {
        std::string out;
        for (unsigned char c : text) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.') out += static_cast<char>(c);
            else out += fmt::format("%{:02X}", c);
        }
        return out;
    }
}

// Fondo de una fila: baja el MP4 (o imagen) y lo reproduce mientras se ve.
class BannerNode : public CCNode {
    std::string m_name;
    async::TaskHolder<web::WebResponse> m_task;
    std::unique_ptr<VideoPlayer> m_player;
    Ref<CCTexture2D> m_texture;
    CCSprite* m_sprite = nullptr;
    CCLabelBMFont* m_info = nullptr;
    std::string m_error;
    std::vector<uint8_t> m_pixels;
    int m_width = 0;
    int m_height = 0;
    bool m_requested = false;
    bool m_ready = false;
    bool m_active = false;

    asp::fs::Path path() const {
        return Mod::get()->getSaveDir() / "banners" / m_name;
    }

    bool isVideo() const {
        return m_name.ends_with(".mp4") || m_name.ends_with(".webm");
    }

    void cover(CCSprite* sprite) {
        auto size = sprite->getTexture()->getContentSize();
        float target = ROW_W / ROW_H;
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
        sprite->setScale(ROW_W / rect.size.width);
        sprite->setPosition({ROW_W / 2, ROW_H / 2});
    }

    // Texto chico en la fila para saber por que no se ve el banner.
    void info(std::string const& text) {
        m_info->setString(text.c_str());
    }

    void showImage() {
        if (m_sprite) return;
        auto sprite = CCSprite::create(this->path().string().c_str());
        if (!sprite) return this->info("no se pudo abrir la imagen");
        this->info("");
        this->cover(sprite);
        this->addChild(sprite);
        m_sprite = sprite;
    }

    void start() {
        if (!m_ready || !m_active) return;
        if (!this->isVideo()) return this->showImage();
        if (!m_player) m_player = std::make_unique<VideoPlayer>(std::filesystem::path(this->path().native()));
    }

    void request() {
        m_requested = true;
        if (this->path().exists()) {
            m_ready = true;
            return;
        }
        auto url = fmt::format("{}/{}", FILES, m_name);
        this->info("descargando banner...");
        m_task.spawn(web::WebRequest().get(url), [this](web::WebResponse res) {
            if (!res.ok()) {
                log::warn("Banner {}: HTTP {} {}", m_name, res.code(), res.errorMessage());
                return this->info(fmt::format("banner: error {}", res.code()));
            }
            if (!utils::file::createDirectoryAll(Mod::get()->getSaveDir() / "banners")
                || !res.into(this->path())) {
                return this->info("banner: no se pudo guardar");
            }
            this->info("");
            m_ready = true;
            this->start();
        });
    }

    bool init(std::string name) {
        if (!CCNode::init()) return false;
        // El nombre viene del servidor: no se aceptan rutas.
        if (name.find_first_of("/\\:") == std::string::npos && name.find("..") == std::string::npos) {
            m_name = std::move(name);
        }
        m_info = CCLabelBMFont::create("", "chatFont.fnt");
        m_info->setScale(.4f);
        m_info->setPosition({ROW_W / 2 + 40.f, 7.f});
        this->addChild(m_info, 1);
        this->scheduleUpdate();
        return true;
    }

    void update(float) override {
        if (!m_player) return;
        if (auto error = m_player->error(); !error.empty() && error != m_error) {
            m_error = error;
            log::warn("Banner {}: {}", m_name, error);
            this->info(error);
        }
        if (!m_player->takeFrame(m_pixels, m_width, m_height)) return;
        this->info("");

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

            if (m_sprite) m_sprite->removeFromParent();
            m_sprite = CCSprite::createWithTexture(texture);
            this->cover(m_sprite);
            this->addChild(m_sprite);
        }
        else {
            ccGLBindTexture2D(m_texture->getName());
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, m_width, m_height, GL_RGBA, GL_UNSIGNED_BYTE, m_pixels.data());
        }
    }

public:
    static BannerNode* create(std::string name) {
        auto ret = new BannerNode();
        if (ret->init(std::move(name))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    void setActive(bool active) {
        if (m_name.empty() || active == m_active) return;
        m_active = active;
        if (!active) {
            m_player.reset();
            return;
        }
        if (!m_requested) this->request();
        this->start();
    }
};

class ListPopup : public Popup {
    struct Row {
        CCNode* node;
        BannerNode* banner;
    };

    async::TaskHolder<web::WebResponse> m_levelsTask;
    async::TaskHolder<web::WebResponse> m_creatorsTask;
    ScrollLayer* m_scroll = nullptr;
    TextInput* m_search = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_pageLabel = nullptr;
    std::vector<Row> m_rows;
    std::unordered_map<int, std::string> m_creators;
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

        m_scroll = ScrollLayer::create(CCSize{ROW_W, VIEW_H});
        // El ancla del ScrollLayer de Geode esta en su centro.
        m_scroll->setPosition({450.f / 2, 34.f + VIEW_H / 2});
        m_mainLayer->addChild(m_scroll);

        m_status = CCLabelBMFont::create("", "bigFont.fnt");
        m_status->setScale(.45f);
        m_mainLayer->addChildAtPosition(m_status, Anchor::Center, {0.f, -10.f}, false);
        m_status->setZOrder(10);

        this->loadCreators();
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

    void loadCreators() {
        auto url = fmt::format("{}/Creators?includeHidden=true&listType=ILL", API);
        m_creatorsTask.spawn(web::WebRequest().get(url), [this](web::WebResponse res) {
            if (!res.ok()) return;
            auto json = res.json();
            if (!json) return;
            for (auto& creator : json.unwrap()) {
                m_creators[creator["id"].asInt().unwrapOr(0)] = creator["name"].asString().unwrapOr("?");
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

    CCLabelBMFont* label(CCNode* parent, std::string const& text, char const* font, float scale, CCPoint pos, float anchorX, float maxWidth) {
        auto node = CCLabelBMFont::create(text.c_str(), font);
        node->setAnchorPoint({anchorX, .5f});
        node->setPosition(pos);
        node->limitLabelWidth(maxWidth, scale, .1f);
        parent->addChild(node, 2);
        return node;
    }

    void build() {
        this->clearRows();
        size_t count = m_levels.isArray() ? m_levels.size() : 0;
        m_status->setString(count ? "" : "Sin resultados");
        m_pageLabel->setString(fmt::format("{} / {}", m_page, m_totalPages).c_str());

        float height = std::max(VIEW_H, count * (ROW_H + GAP));
        m_scroll->m_contentLayer->setContentSize({ROW_W, height});

        size_t index = 0;
        for (auto& entry : m_levels) {
            auto& level = entry["level"];
            auto row = CCNode::create();
            row->setContentSize({ROW_W, ROW_H});
            row->setPosition({0.f, height - (index + 1) * (ROW_H + GAP)});

            auto back = CCLayerColor::create({25, 25, 35, 255}, ROW_W, ROW_H);
            row->addChild(back, -1);
            auto banner = BannerNode::create(level["bannerUrl"].asString().unwrapOr(""));
            row->addChild(banner, 0);
            auto shade = CCLayerColor::create({0, 0, 0, 110}, ROW_W, ROW_H);
            row->addChild(shade, 1);

            std::string creators;
            for (auto& id : entry["creatorIds"]) {
                auto found = m_creators.find(id.asInt().unwrapOr(0));
                if (found == m_creators.end()) continue;
                if (!creators.empty()) creators += ", ";
                creators += found->second;
            }
            if (creators.empty()) creators = level["uploader"].asString().unwrapOr("?");

            auto name = fmt::format("#{} {}", level["rank"].asInt().unwrapOr(0), level["name"].asString().unwrapOr("?"));
            this->label(row, name, "bigFont.fnt", .5f, {10.f, 40.f}, 0.f, 250.f);
            this->label(row, "by " + creators, "chatFont.fnt", .55f, {10.f, 19.f}, 0.f, 250.f);

            bool newPhysics = level["versionPossible"].asString().unwrapOr("") == "2.2";
            auto rate = fmt::format("{:.0f} {}", level["fps"].asDouble().unwrapOr(0), newPhysics ? "TPS" : "FPS");
            int seconds = static_cast<int>(level["levelLength"].asDouble().unwrapOr(0));
            auto length = seconds >= 60 ? fmt::format("{}m {}s", seconds / 60, seconds % 60) : fmt::format("{}s", seconds);
            this->label(row, rate, "bigFont.fnt", .38f, {368.f, 45.f}, 1.f, 90.f);
            this->label(row, length, "bigFont.fnt", .3f, {368.f, 29.f}, 1.f, 90.f);
            auto points = this->label(row, fmt::format("{:.2f} pts", level["levelPoints"].asDouble().unwrapOr(0)),
                "bigFont.fnt", .28f, {368.f, 13.f}, 1.f, 90.f);
            points->setColor({110, 255, 160});

            auto menu = CCMenu::create();
            menu->setPosition({0.f, 0.f});
            row->addChild(menu, 3);

            auto addRowButton = [&](char const* text, float y, auto callback) {
                auto sprite = ButtonSprite::create(text);
                sprite->setScale(.45f);
                auto button = CCMenuItemExt::createSpriteExtra(sprite, [callback](auto) { callback(); });
                button->setPosition({395.f, y});
                menu->addChild(button);
            };
            addRowButton("GD", 41.f, [id = level["levelId"].asString().unwrapOr("")] {
                if (id.empty()) return;
                auto search = GJSearchObject::create(SearchType::Search, id);
                CCDirector::get()->pushScene(CCTransitionFade::create(.5f, LevelBrowserLayer::scene(search)));
            });
            addRowButton("YT", 17.f, [url = level["showcaseLink"].asString().unwrapOr("")] {
                if (url.starts_with("https://")) web::openLinkInBrowser(url);
            });

            m_scroll->m_contentLayer->addChild(row);
            m_rows.push_back({row, banner});
            index++;
        }
        m_scroll->scrollToTop();
        handleTouchPriority(this);
    }

    // Solo las filas a la vista se dibujan y reproducen.
    void update(float) override {
        float offset = m_scroll->m_contentLayer->getPositionY();
        for (auto& row : m_rows) {
            float y = row.node->getPositionY() + offset;
            bool visible = y + ROW_H > 0.f && y < VIEW_H;
            row.node->setVisible(visible);
            row.banner->setActive(visible);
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

class $modify(ImpossibleMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto menu = this->getChildByID("bottom-menu");
        if (!menu) return true;

        auto sprite = CircleButtonSprite::create(CCLabelBMFont::create("ILL", "bigFont.fnt"));
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            ListPopup::create()->show();
        });
        button->setID("list-button"_spr);
        menu->addChild(button);
        menu->updateLayout();
        return true;
    }
};
