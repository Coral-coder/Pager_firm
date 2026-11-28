#if HAS_PAGER_UI

#include "PagerUi.h"
#include "Rain.h"
#include "lvgl.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

LV_FONT_DECLARE(pagerui_font_body_12)
LV_FONT_DECLARE(pagerui_font_bold_12)
LV_FONT_DECLARE(pagerui_font_title_18)
LV_FONT_DECLARE(pagerui_font_mono_10)
LV_FONT_DECLARE(pagerui_font_mono_12)
LV_FONT_DECLARE(pagerui_font_clock_46)

namespace pagerui
{
namespace
{

constexpr int32_t SCREEN_W = 480;
constexpr int32_t SCREEN_H = 222;
constexpr int32_t STATUS_H = 20;
constexpr int32_t RAIL_W = 44;
constexpr int32_t CONTENT_W = SCREEN_W - RAIL_W;
constexpr int32_t CONTENT_H = SCREEN_H - STATUS_H;
constexpr size_t MAX_MESSAGES = 40;
constexpr size_t MAX_CONVERSATIONS = 16;
constexpr size_t MAX_NODES = 24;

struct Look {
    uint32_t bg, panel, line, text, bright, muted, accent, accentInk, bubbleIn, bubbleInText, bubbleOut, bubbleOutText;
    int32_t radius;
    const lv_font_t *body, *bold, *title, *meta;
};

const Look STEALTH = {0x0A0B0D,
                      0x161A20,
                      0x1C2026,
                      0xE8EAED,
                      0xFFFFFF,
                      0x9AA4B2,
                      0xFFB020,
                      0x0A0B0D,
                      0x2A2D33,
                      0xE8EAED,
                      0x0B6FE0,
                      0xFFFFFF,
                      8,
                      &pagerui_font_body_12,
                      &pagerui_font_bold_12,
                      &pagerui_font_title_18,
                      &pagerui_font_mono_10};

const Look MATRIX = {0x000000,
                     0x02140A,
                     0x0B5A2A,
                     0x00E05A,
                     0xCCFFDD,
                     0x00A040,
                     0x00E05A,
                     0x000000,
                     0x06280F,
                     0x00E05A,
                     0x00E05A,
                     0x000000,
                     2,
                     &pagerui_font_mono_12,
                     &pagerui_font_mono_12,
                     &pagerui_font_title_18,
                     &pagerui_font_mono_10};

enum class Screen : uint8_t { Home, Chat, Player, Nodes, Settings };
enum class Focus : uint8_t { Rail, Content };
enum class ChatMode : uint8_t { List, Thread };

struct Message {
    bool mine;
    uint32_t localEpoch;
    std::string sender;
    std::string text;
};

struct Conversation {
    uint32_t peer;
    uint8_t channel;
    std::string title;
    std::vector<Message> messages;
    uint16_t unread;
};

Host *host = nullptr;
Settings cfg;
Status status;
const Look *look = &STEALTH;

std::vector<Conversation> conversations;
std::vector<NodeRow> nodes;

Screen screen = Screen::Home;
Focus focus = Focus::Rail;
ChatMode chatMode = ChatMode::List;
size_t homeSel = 0, chatSel = 0, nodeSel = 0, settingSel = 0, scrollBack = 0, trackSel = 0;
std::vector<std::string> tracks;
PlayerState player;
std::string draft;

lv_obj_t *statusBar = nullptr, *rail = nullptr, *content = nullptr, *rainObj = nullptr, *keyStrip = nullptr;

lv_color_t col(uint32_t hex)
{
    return lv_color_hex(hex);
}

lv_obj_t *box(lv_obj_t *parent, int32_t w, int32_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(o, w, h);
    return o;
}

lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, col(color), 0);
    lv_label_set_text(l, text);
    return l;
}

void fill(lv_obj_t *o, uint32_t color)
{
    lv_obj_set_style_bg_color(o, col(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

void border(lv_obj_t *o, uint32_t color, lv_border_side_t side = LV_BORDER_SIDE_FULL)
{
    lv_obj_set_style_border_color(o, col(color), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_side(o, side, 0);
}

void column(lv_obj_t *o, int32_t gap)
{
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(o, gap, 0);
}

void oneLine(lv_obj_t *l, int32_t width)
{
    lv_obj_set_width(l, width);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(l, lv_font_get_line_height(lv_obj_get_style_text_font(l, LV_PART_MAIN)));
}

bool visible(Screen s)
{
    if (s == Screen::Chat)
        return cfg.showChat;
    if (s == Screen::Nodes)
        return cfg.showNodes;
    if (s == Screen::Player)
        return cfg.showPlayer;
    return true;
}

void clockText(uint32_t epoch, char *out, size_t len)
{
    if (!epoch) {
        snprintf(out, len, "--:--");
        return;
    }
    time_t t = epoch;
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, len, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

uint16_t totalUnread()
{
    uint16_t n = 0;
    for (const auto &c : conversations)
        n += c.unread;
    return n;
}

Conversation &conversationFor(uint32_t peer, uint8_t channel, const char *title)
{
    for (auto &c : conversations)
        if (c.peer == peer && (peer != BROADCAST || c.channel == channel))
            return c;
    if (conversations.size() >= MAX_CONVERSATIONS) {
        // Drop the oldest direct conversation; channels stay.
        for (size_t i = 0; i < conversations.size(); i++)
            if (conversations[i].peer != BROADCAST) {
                conversations.erase(conversations.begin() + i);
                break;
            }
    }
    conversations.push_back({peer, channel, title, {}, 0});
    return conversations.back();
}

void addMessage(Conversation &c, Message m)
{
    if (c.messages.size() >= MAX_MESSAGES)
        c.messages.erase(c.messages.begin());
    c.messages.push_back(std::move(m));
}

// ---------------------------------------------------------------- chrome

void renderStatus()
{
    lv_obj_clean(statusBar);
    char buf[40];
    clockText(status.localEpoch, buf, sizeof(buf));
    lv_obj_t *left = label(statusBar, buf, look->meta, look->text);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, 8, 0);

    std::string right = status.preset;
    snprintf(buf, sizeof(buf), "  %u nodes", status.nodesOnline);
    right += buf;
    if (status.battery <= 100) {
        snprintf(buf, sizeof(buf), "  %u%%%s", status.battery, status.charging ? "+" : "");
        right += buf;
    }
    lv_obj_t *r = label(statusBar, right.c_str(), look->meta, look->muted);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, -8, 0);
}

void renderRail()
{
    lv_obj_clean(rail);
    static const struct {
        Screen screen;
        const char *icon;
    } items[] = {{Screen::Home, LV_SYMBOL_HOME},
                 {Screen::Chat, LV_SYMBOL_ENVELOPE},
                 {Screen::Player, LV_SYMBOL_AUDIO},
                 {Screen::Nodes, LV_SYMBOL_LIST},
                 {Screen::Settings, LV_SYMBOL_SETTINGS}};
    int32_t y = 4;
    for (const auto &item : items) {
        if (!visible(item.screen))
            continue;
        lv_obj_t *b = box(rail, 30, 30);
        lv_obj_set_pos(b, 7, y);
        lv_obj_set_style_radius(b, look->radius, 0);
        bool selected = item.screen == screen;
        uint32_t ink = look->muted;
        if (selected && focus == Focus::Rail) {
            fill(b, look->accent);
            ink = look->accentInk;
        } else if (selected) {
            border(b, look->accent);
            ink = look->accent;
        }
        lv_obj_t *icon = label(b, item.icon, &lv_font_montserrat_16, ink);
        lv_obj_center(icon);
        if (item.screen == Screen::Chat && totalUnread() && !selected) {
            lv_obj_t *dot = box(b, 8, 8);
            lv_obj_set_style_radius(dot, 4, 0);
            fill(dot, look->accent);
            lv_obj_align(dot, LV_ALIGN_TOP_RIGHT, -3, 3);
        }
        y += 33;
    }
}

// A list row that shows the selection the same way on every screen.
lv_obj_t *row(lv_obj_t *parent, int32_t w, int32_t h, bool selected)
{
    lv_obj_t *r = box(parent, w, h);
    if (selected) {
        fill(r, look->panel);
        border(r, focus == Focus::Content ? look->accent : look->line, LV_BORDER_SIDE_LEFT);
        lv_obj_set_style_border_width(r, 2, 0);
    }
    return r;
}

// ---------------------------------------------------------------- home

lv_obj_t *card(lv_obj_t *parent, const char *title, const char *detail, const char *badge, bool selected)
{
    lv_obj_t *c = box(parent, lv_pct(100), 0);
    lv_obj_set_flex_grow(c, 1);
    fill(c, look->bg);
    border(c, selected && focus == Focus::Content ? look->accent : look->line);
    lv_obj_set_style_radius(c, look->radius, 0);
    lv_obj_t *t = label(c, title, look->bold, look->bright);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 10, 8);
    lv_obj_t *d = label(c, detail, look->body, look->muted);
    oneLine(d, 180);
    lv_obj_align(d, LV_ALIGN_TOP_LEFT, 10, 25);
    if (badge && *badge) {
        lv_obj_t *b = label(c, badge, look->meta, look->accentInk);
        fill(b, look->accent);
        lv_obj_set_style_radius(b, look->radius, 0);
        lv_obj_set_style_pad_hor(b, 6, 0);
        lv_obj_set_style_pad_ver(b, 1, 0);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -10, 0);
    }
    return c;
}

// The screens the home cards open, in the order they are drawn.
std::vector<Screen> homeCards()
{
    std::vector<Screen> cards;
    for (Screen s : {Screen::Chat, Screen::Player, Screen::Nodes})
        if (visible(s))
            cards.push_back(s);
    return cards;
}

void renderHome()
{
    char buf[48];
    lv_obj_t *left = box(content, 160, CONTENT_H);
    clockText(status.localEpoch, buf, sizeof(buf));
    lv_obj_t *clock = label(left, buf, &pagerui_font_clock_46, look->bright);
    fill(clock, look->bg);
    lv_obj_set_pos(clock, 12, 12);

    if (status.localEpoch) {
        time_t t = status.localEpoch;
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(buf, sizeof(buf), "%A %d %b", &tm);
    } else {
        snprintf(buf, sizeof(buf), "Clock not set");
    }
    lv_obj_t *date = label(left, buf, look->body, look->muted);
    fill(date, look->bg);
    lv_obj_set_pos(date, 12, 70);

    snprintf(buf, sizeof(buf), "%s  %u online", status.preset, status.nodesOnline);
    lv_obj_t *radio = label(left, buf, look->meta, look->muted);
    fill(radio, look->bg);
    lv_obj_align(radio, LV_ALIGN_BOTTOM_LEFT, 12, -12);

    lv_obj_t *right = box(content, CONTENT_W - 160 - 12, CONTENT_H - 20);
    lv_obj_set_pos(right, 160, 10);
    column(right, 6);

    size_t index = 0;
    if (cfg.showChat) {
        const Conversation *latest = nullptr;
        for (const auto &c : conversations)
            if (c.unread && !c.messages.empty())
                latest = &c;
        uint16_t unread = totalUnread();
        snprintf(buf, sizeof(buf), "%u", unread);
        if (latest)
            card(right, latest->title.c_str(), latest->messages.back().text.c_str(), buf, homeSel == index);
        else
            card(right, "Messages", "Nothing new", "", homeSel == index);
        index++;
    }
    if (cfg.showPlayer) {
        const bool loaded = player.track >= 0 && (size_t)player.track < tracks.size();
        card(right, loaded ? tracks[player.track].c_str() : "Player",
             loaded ? (player.playing ? "Playing" : "Paused") : (tracks.empty() ? "No music on the SD card" : "Nothing playing"),
             loaded ? player.format : "", homeSel == index);
        index++;
    }
    if (cfg.showNodes) {
        snprintf(buf, sizeof(buf), "%u heard", (unsigned)nodes.size());
        card(right, "Nodes", nodes.empty() ? "None heard yet" : nodes.front().longName, buf, homeSel == index);
        index++;
    }
    if (!index) {
        lv_obj_t *hint = label(right, "Everything is hidden. Turn features on in Settings.", look->body, look->muted);
        lv_obj_set_width(hint, lv_pct(100));
    }
}

// ---------------------------------------------------------------- chat

void renderThread(lv_obj_t *pane, int32_t w)
{
    const bool writing = focus == Focus::Content && chatMode == ChatMode::Thread;
    lv_obj_t *list = box(pane, w, CONTENT_H - 28);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_all(list, 6, 0);
    column(list, 4);

    if (chatSel < conversations.size()) {
        const Conversation &c = conversations[chatSel];
        size_t end = c.messages.size() - (scrollBack < c.messages.size() ? scrollBack : 0);
        size_t start = end > 10 ? end - 10 : 0;
        const std::string *lastSender = nullptr;
        for (size_t i = start; i < end; i++) {
            const Message &m = c.messages[i];
            if (!m.mine && c.peer == BROADCAST && (!lastSender || *lastSender != m.sender)) {
                lv_obj_t *who = label(list, m.sender.c_str(), look->meta, look->muted);
                fill(who, look->bg);
            }
            lastSender = m.mine ? nullptr : &m.sender;
            lv_obj_t *line = box(list, lv_pct(100), LV_SIZE_CONTENT);
            lv_obj_t *bubble = label(line, m.text.c_str(), look->body, m.mine ? look->bubbleOutText : look->bubbleInText);
            fill(bubble, m.mine ? look->bubbleOut : look->bubbleIn);
            lv_obj_set_style_radius(bubble, look->radius > 4 ? 12 : look->radius, 0);
            lv_obj_set_style_pad_hor(bubble, 10, 0);
            lv_obj_set_style_pad_ver(bubble, 5, 0);
            lv_obj_set_style_max_width(bubble, w * 3 / 4, 0);
            lv_obj_align(bubble, m.mine ? LV_ALIGN_TOP_RIGHT : LV_ALIGN_TOP_LEFT, 0, 0);
        }
        if (start == end) {
            lv_obj_t *empty = label(list, "No messages yet", look->body, look->muted);
            fill(empty, look->bg);
        }
        lv_obj_update_layout(list);
        lv_obj_scroll_to_y(list, LV_COORD_MAX, LV_ANIM_OFF);
    }

    lv_obj_t *compose = box(pane, w, 28);
    lv_obj_set_pos(compose, 0, CONTENT_H - 28);
    fill(compose, look->bg);
    border(compose, writing ? look->accent : look->line, LV_BORDER_SIDE_TOP);
    lv_obj_t *prompt = label(compose, ">", look->meta, look->accent);
    lv_obj_align(prompt, LV_ALIGN_LEFT_MID, 10, 0);
    std::string shown = writing ? draft + "_" : "Press to write";
    // Keep the end of a long draft in view.
    size_t skip = 0;
    lv_point_t size;
    for (;; skip++) {
        lv_text_get_size(&size, shown.c_str() + skip, look->body, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (size.x <= w - 90 || skip + 1 >= shown.size())
            break;
    }
    lv_obj_t *text = label(compose, shown.c_str() + skip, look->body, writing ? look->text : look->muted);
    lv_obj_align(text, LV_ALIGN_LEFT_MID, 24, 0);
    if (writing) {
        char count[16];
        snprintf(count, sizeof(count), "%u/%u", (unsigned)draft.size(), (unsigned)MAX_TEXT);
        lv_obj_t *counter = label(compose, count, look->meta, look->muted);
        lv_obj_align(counter, LV_ALIGN_RIGHT_MID, -8, 0);
    }
}

void renderChat()
{
    constexpr int32_t LIST_W = 128;
    lv_obj_t *list = box(content, LIST_W, CONTENT_H);
    fill(list, look->bg);
    border(list, look->line, LV_BORDER_SIDE_RIGHT);
    constexpr size_t ROWS = 6;
    size_t first = chatSel >= ROWS ? chatSel - ROWS + 1 : 0;
    for (size_t i = first; i < conversations.size() && i < first + ROWS; i++) {
        const Conversation &c = conversations[i];
        lv_obj_t *r = row(list, LIST_W - 1, 33, i == chatSel);
        lv_obj_set_pos(r, 0, (int32_t)(i - first) * 33);
        lv_obj_t *t = label(r, c.title.c_str(), i == chatSel ? look->bold : look->body, look->text);
        oneLine(t, LIST_W - 40);
        lv_obj_set_pos(t, 10, 4);
        lv_obj_t *kind = label(r, c.peer == BROADCAST ? "channel" : "direct", look->meta, look->muted);
        lv_obj_set_pos(kind, 10, 18);
        if (c.unread) {
            char n[8];
            snprintf(n, sizeof(n), "%u", c.unread);
            lv_obj_t *b = label(r, n, look->meta, look->accentInk);
            fill(b, look->accent);
            lv_obj_set_style_radius(b, look->radius, 0);
            lv_obj_set_style_pad_hor(b, 5, 0);
            lv_obj_align(b, LV_ALIGN_RIGHT_MID, -6, 0);
        }
    }
    if (conversations.empty()) {
        lv_obj_t *none = label(list, "No channels yet", look->body, look->muted);
        lv_obj_set_pos(none, 10, 10);
    }
    lv_obj_t *pane = box(content, CONTENT_W - LIST_W, CONTENT_H);
    lv_obj_set_pos(pane, LIST_W, 0);
    renderThread(pane, CONTENT_W - LIST_W);
}

// ---------------------------------------------------------------- nodes

void agoText(uint32_t secs, char *out, size_t len)
{
    if (secs < 60)
        snprintf(out, len, "now");
    else if (secs < 3600)
        snprintf(out, len, "%um", (unsigned)(secs / 60));
    else if (secs < 86400)
        snprintf(out, len, "%uh", (unsigned)(secs / 3600));
    else
        snprintf(out, len, "%ud", (unsigned)(secs / 86400));
}

void renderNodes()
{
    constexpr size_t ROWS = 6;
    fill(content, look->bg);
    if (nodes.empty()) {
        lv_obj_t *none = label(content, "No nodes heard yet", look->body, look->muted);
        lv_obj_set_pos(none, 12, 12);
        return;
    }
    size_t first = nodeSel >= ROWS ? nodeSel - ROWS + 1 : 0;
    for (size_t i = first; i < nodes.size() && i < first + ROWS; i++) {
        const NodeRow &n = nodes[i];
        lv_obj_t *r = row(content, CONTENT_W, 33, i == nodeSel);
        lv_obj_set_pos(r, 0, (int32_t)(i - first) * 33 + 2);
        lv_obj_t *chip = label(r, n.shortName, look->meta, look->accent);
        lv_obj_set_pos(chip, 12, 10);
        lv_obj_t *name = label(r, n.longName, i == nodeSel ? look->bold : look->body, look->text);
        oneLine(name, 230);
        lv_obj_set_pos(name, 60, 9);
        char buf[32], ago[8];
        agoText(n.secsAgo, ago, sizeof(ago));
        snprintf(buf, sizeof(buf), "%s  %.1f dB", ago, (double)n.snr);
        lv_obj_t *meta = label(r, buf, look->meta, look->muted);
        lv_obj_align(meta, LV_ALIGN_RIGHT_MID, -12, 0);
    }
}

// ---------------------------------------------------------------- settings

constexpr size_t SETTING_ROWS = 6;

void renderSettings()
{
    fill(content, look->bg);
    char brightness[8];
    snprintf(brightness, sizeof(brightness), "%u%%", cfg.brightness);
    const struct {
        const char *name;
        const char *value;
    } rows[SETTING_ROWS] = {{"Theme", cfg.theme == Theme::Matrix ? "Matrix" : "Stealth"},
                            {"Digital rain", cfg.rain ? "On" : "Off"},
                            {"Brightness", brightness},
                            {"Show Chat", cfg.showChat ? "On" : "Off"},
                            {"Show Player", cfg.showPlayer ? "On" : "Off"},
                            {"Show Nodes", cfg.showNodes ? "On" : "Off"}};
    for (size_t i = 0; i < SETTING_ROWS; i++) {
        lv_obj_t *r = row(content, CONTENT_W, 28, i == settingSel);
        lv_obj_set_pos(r, 0, (int32_t)i * 28 + 4);
        bool dim = i == 1 && cfg.theme != Theme::Matrix;
        lv_obj_t *name = label(r, rows[i].name, i == settingSel ? look->bold : look->body, dim ? look->muted : look->text);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_t *value = label(r, rows[i].value, look->meta, dim ? look->muted : look->accent);
        lv_obj_align(value, LV_ALIGN_RIGHT_MID, -12, 0);
    }
    lv_obj_t *hint = label(content, "Wheel moves  -  press changes  -  Esc back", look->meta, look->muted);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 12, -8);
}

// ---------------------------------------------------------------- player

constexpr int32_t STRIP_H = 30;

// One cell per key of the keyboard's top row, drawn across the full width so each label sits over its key.
void renderKeyStrip()
{
    keyStrip = box(lv_screen_active(), SCREEN_W, STRIP_H);
    lv_obj_set_pos(keyStrip, 0, SCREEN_H - STRIP_H);
    fill(keyStrip, look->bg);
    border(keyStrip, look->line, LV_BORDER_SIDE_TOP);
    const struct {
        const char *key;
        const char *action;
        bool on;
    } cells[10] = {{"Q", "Prev", false},           {"W", player.playing ? "Pause" : "Play", player.playing},
                   {"E", "Next", false},           {"R", "-10s", false},
                   {"T", "+10s", false},           {"Y", "Shuffle", player.shuffle},
                   {"U", "Repeat", player.repeat}, {"I", "Vol-", false},
                   {"O", "Vol+", false},           {"P", "Scan", false}};
    for (int32_t i = 0; i < 10; i++) {
        lv_obj_t *cell = box(keyStrip, SCREEN_W / 10, STRIP_H);
        lv_obj_set_pos(cell, i * (SCREEN_W / 10), 0);
        if (i)
            border(cell, look->line, LV_BORDER_SIDE_LEFT);
        if (cells[i].on)
            fill(cell, look->accent);
        lv_obj_t *key = label(cell, cells[i].key, look->meta, cells[i].on ? look->accentInk : look->muted);
        lv_obj_align(key, LV_ALIGN_TOP_MID, 0, 2);
        lv_obj_t *action = label(cell, cells[i].action, look->meta, cells[i].on ? look->accentInk : look->text);
        lv_obj_align(action, LV_ALIGN_BOTTOM_MID, 0, -2);
    }
}

void renderPlayer()
{
    constexpr int32_t LIST_W = 150, PANE_H = CONTENT_H - STRIP_H, ROW_H = 28;
    constexpr size_t ROWS = 6;
    lv_obj_t *list = box(content, LIST_W, PANE_H);
    fill(list, look->bg);
    border(list, look->line, LV_BORDER_SIDE_RIGHT);
    size_t first = trackSel >= ROWS ? trackSel - ROWS + 1 : 0;
    for (size_t i = first; i < tracks.size() && i < first + ROWS; i++) {
        const bool current = player.track >= 0 && (size_t)player.track == i;
        lv_obj_t *r = row(list, LIST_W - 1, ROW_H, i == trackSel);
        lv_obj_set_pos(r, 0, (int32_t)(i - first) * ROW_H + 2);
        lv_obj_t *name = label(r, tracks[i].c_str(), current ? look->bold : look->body, current ? look->accent : look->text);
        oneLine(name, LIST_W - 20);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 10, 0);
    }

    lv_obj_t *pane = box(content, CONTENT_W - LIST_W, PANE_H);
    lv_obj_set_pos(pane, LIST_W, 0);
    fill(pane, look->bg);
    if (tracks.empty()) {
        lv_obj_t *none = label(pane, "No music found on the SD card.\nAdd MP3, FLAC, WAV, Opus or AAC files, then press P.",
                               look->body, look->muted);
        lv_obj_set_width(none, CONTENT_W - LIST_W - 28);
        lv_obj_set_pos(none, 14, 12);
        return;
    }
    const bool loaded = player.track >= 0 && (size_t)player.track < tracks.size();
    lv_obj_t *title = label(pane, loaded ? tracks[player.track].c_str() : "Nothing playing", look->title, look->bright);
    oneLine(title, CONTENT_W - LIST_W - 28);
    lv_obj_set_pos(title, 14, 12);

    char buf[48];
    snprintf(buf, sizeof(buf), "%s%svol %u%%", loaded ? player.format : "", loaded ? "  " : "", player.volume);
    lv_obj_t *meta = label(pane, buf, look->meta, look->muted);
    lv_obj_set_pos(meta, 14, 40);
    lv_obj_t *state = label(pane, loaded ? (player.playing ? "Playing" : "Paused") : "Wheel picks a track, press plays",
                            look->body, loaded && player.playing ? look->accent : look->muted);
    lv_obj_set_pos(state, 14, 58);

    lv_obj_t *track = box(pane, CONTENT_W - LIST_W - 28, 4);
    lv_obj_set_style_radius(track, 2, 0);
    fill(track, look->line);
    lv_obj_align(track, LV_ALIGN_BOTTOM_LEFT, 14, -30);
    if (loaded && player.progress) {
        lv_obj_t *done = box(track, (CONTENT_W - LIST_W - 28) * LV_MIN(player.progress, 100) / 100, 4);
        lv_obj_set_style_radius(done, 2, 0);
        fill(done, look->accent);
    }
    snprintf(buf, sizeof(buf), "%u:%02u", (unsigned)(player.elapsedSec / 60), (unsigned)(player.elapsedSec % 60));
    lv_obj_t *elapsed = label(pane, loaded ? buf : "", look->meta, look->muted);
    lv_obj_align(elapsed, LV_ALIGN_BOTTOM_LEFT, 14, -10);
}

void renderContent()
{
    lv_obj_clean(content);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    if (keyStrip)
        lv_obj_delete(keyStrip);
    keyStrip = nullptr;
    switch (screen) {
    case Screen::Home:
        renderHome();
        break;
    case Screen::Chat:
        renderChat();
        break;
    case Screen::Player:
        renderPlayer();
        renderKeyStrip();
        break;
    case Screen::Nodes:
        renderNodes();
        break;
    case Screen::Settings:
        renderSettings();
        break;
    }
}

void build()
{
    look = cfg.theme == Theme::Matrix ? &MATRIX : &STEALTH;
    lv_obj_t *root = lv_screen_active();
    lv_obj_clean(root);
    lv_obj_remove_style_all(root);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    fill(root, look->bg);

    rainObj = nullptr;
    keyStrip = nullptr;
    if (cfg.theme == Theme::Matrix && cfg.rain) {
        rainObj = rain::create(root);
        lv_obj_set_pos(rainObj, RAIL_W, STATUS_H);
        lv_obj_set_size(rainObj, CONTENT_W, CONTENT_H);
    }

    statusBar = box(root, SCREEN_W, STATUS_H);
    fill(statusBar, look->bg);
    border(statusBar, look->line, LV_BORDER_SIDE_BOTTOM);

    rail = box(root, RAIL_W, CONTENT_H);
    lv_obj_set_pos(rail, 0, STATUS_H);
    fill(rail, look->bg);
    border(rail, look->line, LV_BORDER_SIDE_RIGHT);

    content = box(root, CONTENT_W, CONTENT_H);
    lv_obj_set_pos(content, RAIL_W, STATUS_H);

    renderStatus();
    renderRail();
    renderContent();
}

void refresh()
{
    renderRail();
    renderContent();
}

// ---------------------------------------------------------------- input

void stepScreen(int dir)
{
    static const Screen order[] = {Screen::Home, Screen::Chat, Screen::Player, Screen::Nodes, Screen::Settings};
    constexpr int COUNT = 5;
    int i = 0;
    while (order[i] != screen)
        i++;
    do {
        i = (i + dir + COUNT) % COUNT;
    } while (!visible(order[i]));
    screen = order[i];
}

void step(size_t &sel, size_t count, int dir)
{
    if (!count)
        sel = 0;
    else if (dir > 0)
        sel = sel + 1 < count ? sel + 1 : sel;
    else
        sel = sel ? sel - 1 : 0;
}

void openConversation(size_t index)
{
    screen = Screen::Chat;
    focus = Focus::Content;
    chatMode = ChatMode::Thread;
    chatSel = index;
    scrollBack = 0;
    draft.clear();
    if (index < conversations.size())
        conversations[index].unread = 0;
}

void changeSetting()
{
    switch (settingSel) {
    case 0:
        cfg.theme = cfg.theme == Theme::Matrix ? Theme::Stealth : Theme::Matrix;
        break;
    case 1:
        cfg.rain = !cfg.rain;
        break;
    case 2:
        cfg.brightness = cfg.brightness >= 100 ? 20 : cfg.brightness + 20;
        host->setBrightness(cfg.brightness);
        break;
    case 3:
        cfg.showChat = !cfg.showChat;
        break;
    case 4:
        cfg.showPlayer = !cfg.showPlayer;
        break;
    case 5:
        cfg.showNodes = !cfg.showNodes;
        break;
    }
    host->saveSettings(cfg);
    build();
}

void sendDraft()
{
    if (draft.empty() || chatSel >= conversations.size())
        return;
    Conversation &c = conversations[chatSel];
    host->sendText(c.peer, c.channel, draft.c_str());
    addMessage(c, {true, status.localEpoch, "", draft});
    draft.clear();
    scrollBack = 0;
}

void keyInContent(Key key, char c)
{
    const bool leave = key == Key::Cancel || key == Key::Back;
    if (screen == Screen::Chat && chatMode == ChatMode::Thread) {
        if (key == Key::Char && c >= 0x20 && draft.size() < MAX_TEXT)
            draft.push_back(c);
        else if (key == Key::Back && !draft.empty())
            draft.pop_back();
        else if (key == Key::Press)
            sendDraft();
        else if (key == Key::Prev && chatSel < conversations.size() && scrollBack + 1 < conversations[chatSel].messages.size())
            scrollBack++;
        else if (key == Key::Next && scrollBack)
            scrollBack--;
        else if (leave)
            chatMode = ChatMode::List;
        return;
    }
    if (leave) {
        focus = Focus::Rail;
        return;
    }
    const int dir = key == Key::Next ? 1 : key == Key::Prev ? -1 : 0;
    switch (screen) {
    case Screen::Home:
        if (dir) {
            step(homeSel, homeCards().size(), dir);
        } else if (key == Key::Press && homeSel < homeCards().size()) {
            screen = homeCards()[homeSel];
            chatMode = ChatMode::List;
        }
        break;
    case Screen::Player:
        if (dir)
            step(trackSel, tracks.size(), dir);
        else if (key == Key::Press && trackSel < tracks.size())
            host->player(PlayerCmd::Play, (int)trackSel);
        break;
    case Screen::Chat:
        if (dir) {
            step(chatSel, conversations.size(), dir);
            scrollBack = 0;
        } else if (key == Key::Press && chatSel < conversations.size()) {
            openConversation(chatSel);
        }
        break;
    case Screen::Nodes:
        if (dir)
            step(nodeSel, nodes.size(), dir);
        else if (key == Key::Press && nodeSel < nodes.size() && cfg.showChat) {
            const NodeRow &n = nodes[nodeSel];
            Conversation &c = conversationFor(n.num, 0, n.longName[0] ? n.longName : n.shortName);
            openConversation(&c - conversations.data());
        }
        break;
    case Screen::Settings:
        if (dir)
            step(settingSel, SETTING_ROWS, dir);
        else if (key == Key::Press)
            changeSetting();
        break;
    }
}

} // namespace

namespace
{
// The top keyboard row drives playback whenever the Player screen is showing.
bool mediaKey(char c)
{
    switch (c | 0x20) {
    case 'q':
        host->player(PlayerCmd::Prev, 0);
        return true;
    case 'w':
        host->player(PlayerCmd::Toggle, 0);
        return true;
    case 'e':
        host->player(PlayerCmd::Next, 0);
        return true;
    case 'r':
        host->player(PlayerCmd::Seek, -10);
        return true;
    case 't':
        host->player(PlayerCmd::Seek, 10);
        return true;
    case 'y':
        host->player(PlayerCmd::Shuffle, 0);
        return true;
    case 'u':
        host->player(PlayerCmd::Repeat, 0);
        return true;
    case 'i':
        host->player(PlayerCmd::Volume, -5);
        return true;
    case 'o':
        host->player(PlayerCmd::Volume, 5);
        return true;
    case 'p':
        host->player(PlayerCmd::Rescan, 0);
        return true;
    default:
        return false;
    }
}
} // namespace

void init(Host *h, const Settings &s)
{
    host = h;
    cfg = s;
    build();
}

void onKey(Key key, char c)
{
    if (!content)
        return;
    if (screen == Screen::Player && key == Key::Char && mediaKey(c))
        return;
    if (focus == Focus::Rail) {
        if (key == Key::Next || key == Key::Prev) {
            stepScreen(key == Key::Next ? 1 : -1);
            chatMode = ChatMode::List;
        } else if (key == Key::Press || key == Key::Tab) {
            focus = Focus::Content;
        }
    } else {
        keyInContent(key, c);
    }
    if (!visible(screen))
        screen = Screen::Home;
    refresh();
}

void onStatus(const Status &s)
{
    const bool minuteChanged = s.localEpoch / 60 != status.localEpoch / 60;
    const bool changed = minuteChanged || s.battery != status.battery || s.charging != status.charging ||
                         s.nodesOnline != status.nodesOnline || strcmp(s.preset, status.preset) != 0;
    status = s;
    if (!content || !changed)
        return;
    renderStatus();
    if (screen == Screen::Home)
        renderContent();
}

void onText(const TextMessage &m)
{
    char channelTitle[16];
    snprintf(channelTitle, sizeof(channelTitle), "Channel %u", m.channel);
    Conversation &c = conversationFor(m.peer, m.channel, m.peer == BROADCAST ? channelTitle : m.sender);
    addMessage(c, {false, m.localEpoch, m.sender, m.text});
    const size_t index = &c - conversations.data();
    const bool reading = screen == Screen::Chat && chatSel == index && focus == Focus::Content && chatMode == ChatMode::Thread;
    if (reading)
        scrollBack = 0;
    else
        c.unread++;
    if (content)
        refresh();
}

void onNodes(const NodeRow *rows, size_t count)
{
    nodes.assign(rows, rows + (count < MAX_NODES ? count : MAX_NODES));
    if (nodeSel >= nodes.size())
        nodeSel = nodes.empty() ? 0 : nodes.size() - 1;
    if (content && (screen == Screen::Nodes || screen == Screen::Home) && focus == Focus::Rail)
        renderContent();
}

void onChannels(const Channel *channels, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        Conversation &c = conversationFor(BROADCAST, channels[i].index, channels[i].name);
        c.title = channels[i].name;
    }
    if (content && screen == Screen::Chat)
        renderContent();
}

void onTracks(const char *const *names, size_t count)
{
    tracks.assign(names, names + count);
    if (trackSel >= tracks.size())
        trackSel = tracks.empty() ? 0 : tracks.size() - 1;
    if (content && (screen == Screen::Player || screen == Screen::Home))
        renderContent();
}

void onPlayerState(const PlayerState &state)
{
    const bool changed = memcmp(&state, &player, sizeof(player)) != 0;
    player = state;
    if (content && changed && (screen == Screen::Player || screen == Screen::Home))
        renderContent();
}

void setActive(bool active)
{
    if (rainObj)
        rain::setRunning(active);
}

const Settings &settings()
{
    return cfg;
}

} // namespace pagerui

#endif
