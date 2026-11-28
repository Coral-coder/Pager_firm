// Host-side renderer for the pager UI: drives pagerui with scripted input and
// writes one PPM per scene.
#include "PagerUi.h"
#include "lvgl.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace pagerui;

static const int W = 480, H = 222;
static uint16_t frame[W * H];
static std::string outDir = ".";

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    const uint16_t *src = (const uint16_t *)px;
    for (int y = area->y1; y <= area->y2; y++)
        for (int x = area->x1; x <= area->x2; x++)
            frame[y * W + x] = *src++;
    lv_display_flush_ready(disp);
}

static void run(int ms)
{
    for (int t = 0; t < ms; t += 5) {
        lv_tick_inc(5);
        lv_timer_handler();
    }
}

static void snap(const char *name)
{
    run(60);
    std::string path = outDir + "/" + name + ".ppm";
    FILE *f = fopen(path.c_str(), "wb");
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t p = frame[i];
        uint8_t rgb[3] = {(uint8_t)((p >> 11) * 255 / 31), (uint8_t)(((p >> 5) & 63) * 255 / 63), (uint8_t)((p & 31) * 255 / 31)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

struct SimHost : Host {
    std::vector<std::string> sent;
    Settings saved;
    void sendText(uint32_t peer, uint8_t channel, const char *text) override
    {
        char buf[300];
        snprintf(buf, sizeof(buf), "%08x/%u:%s", (unsigned)peer, channel, text);
        sent.push_back(buf);
    }
    void saveSettings(const Settings &s) override { saved = s; }
    void setBrightness(uint8_t) override {}
    void player(PlayerCmd cmd, int arg) override
    {
        char buf[32];
        snprintf(buf, sizeof(buf), "player:%d:%d", (int)cmd, arg);
        sent.push_back(buf);
    }
};

static void type(const char *s)
{
    for (; *s; s++)
        onKey(Key::Char, *s);
}

static void keys(Key key, int count)
{
    while (count--)
        onKey(key);
}

static TextMessage msg(uint32_t peer, uint8_t channel, const char *sender, const char *text)
{
    TextMessage m;
    m.peer = peer;
    m.channel = channel;
    m.localEpoch = 1795876320;
    snprintf(m.sender, sizeof(m.sender), "%s", sender);
    snprintf(m.text, sizeof(m.text), "%s", text);
    return m;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        outDir = argv[1];
    lv_init();
    lv_display_t *disp = lv_display_create(W, H);
    static uint8_t buf[W * 30 * 2];
    lv_display_set_buffers(disp, buf, nullptr, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush);

    SimHost host;
    init(&host, Settings());

    Status st;
    st.localEpoch = 1795876320; // 2026-11-28 14:32 local
    st.battery = 82;
    st.nodesOnline = 12;
    snprintf(st.preset, sizeof(st.preset), "LongFast");
    onStatus(st);
    Channel ch[2] = {{0, "LongFast"}, {1, "Hikers"}};
    onChannels(ch, 2);
    NodeRow rows[3] = {{0x11223344, "MARA", "Mara Base", 40, 6.5f},
                       {0x55667788, "JNS", "Jonas", 900, -3.25f},
                       {0x99aabbcc, "HILL", "Hill repeater", 7300, 9.0f}};
    onNodes(rows, 3);
    snap("01-home-empty");

    onText(msg(BROADCAST, 0, "Jonas", "Anyone on the ridge today?"));
    onText(msg(0x11223344, 0, "Mara Base", "Leaving the car park now"));
    onText(msg(0x11223344, 0, "Mara Base",
               "At the trailhead, where are you? Bring the long rope and the "
               "spare batteries please"));
    snap("02-home-unread");

    onKey(Key::Next); // rail -> Chat
    snap("03-chat-list");
    onKey(Key::Press); // into the list
    onKey(Key::Next);
    onKey(Key::Next);  // Mara
    onKey(Key::Press); // open thread
    type("On the ridge, 20 min out");
    snap("04-chat-typing");
    onKey(Key::Press); // send
    onText(msg(0x11223344, 0, "Mara Base", "ok"));
    snap("05-chat-sent");
    printf("sent: %s\n", host.sent.empty() ? "(none)" : host.sent[0].c_str());

    onKey(Key::Cancel);
    onKey(Key::Cancel); // back to the rail, on Chat
    keys(Key::Next, 2); // Nodes
    onKey(Key::Press);
    onKey(Key::Next);
    snap("06-nodes");
    onKey(Key::Cancel);
    onKey(Key::Next); // Settings
    onKey(Key::Press);
    snap("07-settings");
    onKey(Key::Press); // theme -> Matrix
    run(2500);
    snap("08-settings-matrix");
    printf("saved theme=%d rain=%d\n", (int)host.saved.theme, (int)host.saved.rain);
    onKey(Key::Cancel);
    keys(Key::Prev, 4); // Home
    run(1500);
    snap("09-home-matrix");
    onKey(Key::Next); // Chat
    onKey(Key::Press);
    keys(Key::Next, 2);
    onKey(Key::Press);
    run(1500);
    snap("10-chat-matrix");
    onKey(Key::Cancel);
    onKey(Key::Cancel);
    keys(Key::Next, 3); // Settings
    onKey(Key::Press);
    keys(Key::Next, 3);
    onKey(Key::Press); // hide Chat
    onKey(Key::Cancel);
    keys(Key::Prev, 3); // Home
    snap("11-chat-hidden");

    // Player: back to Stealth with every feature shown.
    init(&host, Settings());
    onChannels(ch, 2);
    onNodes(rows, 3);
    onKey(Key::Next);
    onKey(Key::Next); // Player
    snap("12-player-empty");
    const char *names[] = {"01 Opening.flac",   "02 Night Drive.flac", "03 A Very Long Track Name That Needs Dots.mp3",
                           "04 Static.opus",    "05 Low Tide.wav",     "06 Relay.mp3",
                           "07 Last Light.flac"};
    onTracks(names, 7);
    onKey(Key::Press);
    onKey(Key::Next);
    onKey(Key::Press); // play track 2
    printf("player: %s\n", host.sent.back().c_str());
    PlayerState ps;
    ps.track = 1;
    ps.playing = true;
    ps.progress = 29;
    ps.elapsedSec = 72;
    ps.shuffle = true;
    snprintf(ps.format, sizeof(ps.format), "FLAC");
    onPlayerState(ps);
    snap("13-player-playing");
    onKey(Key::Char, 'w');
    onKey(Key::Char, 'O');
    printf("player: %s / %s\n", host.sent[host.sent.size() - 2].c_str(), host.sent.back().c_str());
    onKey(Key::Cancel);
    onKey(Key::Prev);
    onKey(Key::Prev); // Home
    snap("14-home-player");
    return 0;
}
