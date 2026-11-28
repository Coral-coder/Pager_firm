#include "configuration.h"

#if HAS_PAGER_UI

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <Preferences.h>

#include "DisplayFormatters.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "PagerPlayer.h"
#include "PagerUi.h"
#include "PowerStatus.h"
#include "Router.h"
#include "SPILock.h"
#include "Throttle.h"
#include "concurrency/OSThread.h"
#include "gps/RTC.h"
#include "input/InputBroker.h"
#include "lvgl.h"
#include "mesh/Channels.h"
#include "mesh/Default.h"
#include "modules/TextMessageModule.h"
#include "sleep.h"

#include <algorithm>
#include <string>
#include <vector>

namespace
{

constexpr uint16_t SCREEN_W = 480;
constexpr uint16_t SCREEN_H = 222;
constexpr uint32_t BUFFER_ROWS = 30;
constexpr uint32_t STATUS_INTERVAL_MS = 1000;
constexpr uint32_t NODES_INTERVAL_MS = 10000;
constexpr uint32_t CHANNELS_INTERVAL_MS = 60000;

class PagerPanel : public lgfx::LGFX_Device
{
    lgfx::Panel_ST7796 panel;
    lgfx::Bus_SPI bus;
    lgfx::Light_PWM light;

  public:
    PagerPanel()
    {
        {
            auto cfg = bus.config();
            cfg.spi_host = ST7796_SPI_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = SPI_FREQUENCY;
            cfg.freq_read = SPI_READ_FREQUENCY;
            cfg.spi_3wire = false;
            cfg.use_lock = false; // spiLock serialises the bus with the radio and the SD card
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = ST7796_SCK;
            cfg.pin_mosi = ST7796_SDA;
            cfg.pin_miso = ST7796_MISO;
            cfg.pin_dc = ST7796_RS;
            bus.config(cfg);
            panel.setBus(&bus);
        }
        {
            auto cfg = panel.config();
            cfg.pin_cs = ST7796_CS;
            cfg.pin_rst = ST7796_RESET;
            cfg.pin_busy = ST7796_BUSY;
            cfg.panel_width = TFT_WIDTH;
            cfg.panel_height = TFT_HEIGHT;
            cfg.offset_x = TFT_OFFSET_X;
            cfg.offset_y = TFT_OFFSET_Y;
            cfg.offset_rotation = TFT_OFFSET_ROTATION;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits = 1;
            cfg.readable = true;
            cfg.invert = true;
            cfg.rgb_order = false;
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            panel.config(cfg);
        }
        {
            auto cfg = light.config();
            cfg.pin_bl = ST7796_BL;
            cfg.invert = false;
            cfg.freq = 44100;
            cfg.pwm_channel = 7;
            light.config(cfg);
            panel.setLight(&light);
        }
        setPanel(&panel);
    }
};

struct UiEvent {
    enum Type : uint8_t { KeyPress, StatusUpdate, Text, Nodes, Channels, Tracks, Player } type;
    pagerui::Key key;
    char c;
    void *payload; // heap object owned by the receiver; type depends on `type`
};

struct Outgoing {
    uint32_t peer;
    uint8_t channel;
    char text[pagerui::MAX_TEXT + 1];
};

PagerPanel *tft = nullptr;
QueueHandle_t toUi = nullptr;
QueueHandle_t toMesh = nullptr;
concurrency::OSThread *syncThread = nullptr;
volatile bool displayAwake = true;
uint32_t lastInputMs = 0;

uint8_t backlightFor(uint8_t percent)
{
    return (uint8_t)(255u * percent / 100u);
}

void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    const uint32_t w = lv_area_get_width(area);
    const uint32_t h = lv_area_get_height(area);
    spiLock->lock();
    tft->startWrite();
    tft->setAddrWindow(area->x1, area->y1, w, h);
    tft->pushPixelsDMA((uint16_t *)px, w * h);
    tft->endWrite();
    spiLock->unlock();
    lv_display_flush_ready(disp);
}

class BridgeHost : public pagerui::Host
{
  public:
    void sendText(uint32_t peer, uint8_t channel, const char *text) override
    {
        auto *out = new Outgoing{peer, channel, {0}};
        strlcpy(out->text, text, sizeof(out->text));
        if (xQueueSend(toMesh, &out, 0) != pdTRUE) {
            delete out;
            return;
        }
        syncThread->setIntervalFromNow(0);
        concurrency::mainDelay.interrupt();
    }

    void saveSettings(const pagerui::Settings &s) override
    {
        Preferences prefs;
        prefs.begin("pagerui", false);
        prefs.putUChar("theme", (uint8_t)s.theme);
        prefs.putBool("rain", s.rain);
        prefs.putBool("chat", s.showChat);
        prefs.putBool("nodes", s.showNodes);
        prefs.putBool("player", s.showPlayer);
        prefs.putUChar("bright", s.brightness);
        prefs.end();
    }

    void setBrightness(uint8_t percent) override { tft->setBrightness(backlightFor(percent)); }

    void player(pagerui::PlayerCmd cmd, int arg) override { pagerplayer::command(cmd, arg); }
};

BridgeHost host;

pagerui::Settings loadSettings()
{
    pagerui::Settings s;
    Preferences prefs;
    prefs.begin("pagerui", true);
    s.theme = prefs.getUChar("theme", 0) == 1 ? pagerui::Theme::Matrix : pagerui::Theme::Stealth;
    s.rain = prefs.getBool("rain", s.rain);
    s.showChat = prefs.getBool("chat", s.showChat);
    s.showNodes = prefs.getBool("nodes", s.showNodes);
    s.showPlayer = prefs.getBool("player", s.showPlayer);
    s.brightness = constrain(prefs.getUChar("bright", s.brightness), 20, 100);
    prefs.end();
    return s;
}

void post(UiEvent::Type type, void *payload, pagerui::Key key = pagerui::Key::Next, char c = 0)
{
    UiEvent e{type, key, c, payload};
    if (toUi && xQueueSend(toUi, &e, 0) == pdTRUE)
        return;
    switch (type) {
    case UiEvent::StatusUpdate:
        delete static_cast<pagerui::Status *>(payload);
        break;
    case UiEvent::Text:
        delete static_cast<pagerui::TextMessage *>(payload);
        break;
    case UiEvent::Nodes:
        delete static_cast<std::vector<pagerui::NodeRow> *>(payload);
        break;
    case UiEvent::Channels:
        delete static_cast<std::vector<pagerui::Channel> *>(payload);
        break;
    case UiEvent::Tracks:
        delete static_cast<std::vector<std::string> *>(payload);
        break;
    case UiEvent::Player:
        delete static_cast<pagerui::PlayerState *>(payload);
        break;
    case UiEvent::KeyPress:
        break;
    }
}

void setDisplayAwake(bool awake)
{
    if (awake == displayAwake)
        return;
    displayAwake = awake;
    spiLock->lock();
    if (awake)
        tft->wakeup();
    else
        tft->sleep();
    spiLock->unlock();
    tft->setBrightness(awake ? backlightFor(pagerui::settings().brightness) : 0);
    pagerui::setActive(awake);
    if (awake)
        lv_obj_invalidate(lv_screen_active());
}

void handle(const UiEvent &e)
{
    switch (e.type) {
    case UiEvent::KeyPress:
        lastInputMs = millis();
        // The key that wakes the display is not also a command.
        if (!displayAwake)
            setDisplayAwake(true);
        else
            pagerui::onKey(e.key, e.c);
        break;
    case UiEvent::StatusUpdate: {
        auto *s = static_cast<pagerui::Status *>(e.payload);
        pagerui::onStatus(*s);
        delete s;
        break;
    }
    case UiEvent::Text: {
        auto *m = static_cast<pagerui::TextMessage *>(e.payload);
        pagerui::onText(*m);
        delete m;
        lastInputMs = millis();
        setDisplayAwake(true);
        break;
    }
    case UiEvent::Nodes: {
        auto *rows = static_cast<std::vector<pagerui::NodeRow> *>(e.payload);
        pagerui::onNodes(rows->data(), rows->size());
        delete rows;
        break;
    }
    case UiEvent::Channels: {
        auto *channelList = static_cast<std::vector<pagerui::Channel> *>(e.payload);
        pagerui::onChannels(channelList->data(), channelList->size());
        delete channelList;
        break;
    }
    case UiEvent::Tracks: {
        auto *names = static_cast<std::vector<std::string> *>(e.payload);
        std::vector<const char *> pointers;
        for (const auto &name : *names)
            pointers.push_back(name.c_str());
        pagerui::onTracks(pointers.data(), pointers.size());
        delete names;
        break;
    }
    case UiEvent::Player: {
        auto *state = static_cast<pagerui::PlayerState *>(e.payload);
        pagerui::onPlayerState(*state);
        delete state;
        break;
    }
    }
}

void uiTask(void *)
{
    lastInputMs = millis();
    while (true) {
        UiEvent e;
        while (xQueueReceive(toUi, &e, 0) == pdTRUE)
            handle(e);
        const uint32_t timeoutMs = Default::getConfiguredOrDefaultMs(config.display.screen_on_secs, default_screen_on_secs);
        if (displayAwake && Throttle::hasElapsed(lastInputMs, timeoutMs))
            setDisplayAwake(false);
        lv_timer_handler();
        // Wait on the queue instead of spinning, so an idle display costs almost
        // nothing.
        xQueuePeek(toUi, &e, pdMS_TO_TICKS(displayAwake ? 10 : 250));
    }
}

// Runs on the main thread: the only code here that touches mesh state.
class PagerUiSync : public concurrency::OSThread
{
  public:
    PagerUiSync() : OSThread("PagerUi") {}

  protected:
    int32_t runOnce() override
    {
        attach();
        pagerplayer::serviceMainThread();
        sendQueued();
        if (Throttle::hasElapsed(lastStatusMs, STATUS_INTERVAL_MS) || !lastStatusMs) {
            lastStatusMs = millis();
            pushStatus();
        }
        if (Throttle::hasElapsed(lastNodesMs, NODES_INTERVAL_MS) || !lastNodesMs) {
            lastNodesMs = millis();
            pushNodes();
        }
        if (Throttle::hasElapsed(lastChannelsMs, CHANNELS_INTERVAL_MS) || !lastChannelsMs) {
            lastChannelsMs = millis();
            pushChannels();
        }
        return STATUS_INTERVAL_MS;
    }

  private:
    void attach()
    {
        if (!inputAttached && inputBroker) {
            inputObserver.observe(inputBroker);
            inputAttached = true;
        }
        if (!textAttached && textMessageModule) {
            textObserver.observe(textMessageModule);
            textAttached = true;
        }
    }

    int onInput(const InputEvent *e)
    {
        using pagerui::Key;
        switch (e->inputEvent) {
        case INPUT_BROKER_SELECT:
            post(UiEvent::KeyPress, nullptr, Key::Press);
            break;
        case INPUT_BROKER_BACK:
            post(UiEvent::KeyPress, nullptr, Key::Back);
            break;
        case INPUT_BROKER_CANCEL:
            post(UiEvent::KeyPress, nullptr, Key::Cancel);
            break;
        // The pager's wheel reports USER_PRESS clockwise and ALT_PRESS
        // counter-clockwise.
        case INPUT_BROKER_USER_PRESS:
        case INPUT_BROKER_DOWN:
        case INPUT_BROKER_RIGHT:
            post(UiEvent::KeyPress, nullptr, Key::Next);
            break;
        case INPUT_BROKER_ALT_PRESS:
        case INPUT_BROKER_UP:
        case INPUT_BROKER_LEFT:
            post(UiEvent::KeyPress, nullptr, Key::Prev);
            break;
        case INPUT_BROKER_ANYKEY:
            if (e->kbchar == INPUT_BROKER_MSG_TAB)
                post(UiEvent::KeyPress, nullptr, Key::Tab);
            else if (e->kbchar >= 0x20 && e->kbchar < 0x7F)
                post(UiEvent::KeyPress, nullptr, Key::Char, (char)e->kbchar);
            break;
        default:
            break;
        }
        return 0;
    }

    int onText(const meshtastic_MeshPacket *mp)
    {
        if (mp->from == 0 || mp->from == nodeDB->getNodeNum())
            return 0;
        auto *m = new pagerui::TextMessage();
        m->peer = isBroadcast(mp->to) ? pagerui::BROADCAST : mp->from;
        m->channel = mp->channel;
        m->localEpoch = getValidTime(RTCQualityDevice, true);
        const meshtastic_NodeInfoLite *node = nodeDB->getMeshNode(mp->from);
        if (node && nodeInfoLiteHasUser(node) && node->long_name[0])
            strlcpy(m->sender, node->long_name, sizeof(m->sender));
        else
            snprintf(m->sender, sizeof(m->sender), "!%08x", (unsigned)mp->from);
        const size_t n = std::min<size_t>(mp->decoded.payload.size, pagerui::MAX_TEXT);
        memcpy(m->text, mp->decoded.payload.bytes, n);
        m->text[n] = 0;
        post(UiEvent::Text, m);
        return 0;
    }

    void sendQueued()
    {
        Outgoing *out;
        while (xQueueReceive(toMesh, &out, 0) == pdTRUE) {
            meshtastic_MeshPacket *p = router->allocForSending();
            p->to = out->peer == pagerui::BROADCAST ? NODENUM_BROADCAST : out->peer;
            p->channel = out->channel;
            p->want_ack = true;
            p->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
            p->decoded.payload.size = strnlen(out->text, sizeof(out->text));
            memcpy(p->decoded.payload.bytes, out->text, p->decoded.payload.size);
            service->sendToMesh(p, RX_SRC_LOCAL, true);
            delete out;
        }
    }

    void pushStatus()
    {
        auto *s = new pagerui::Status();
        s->localEpoch = getValidTime(RTCQualityDevice, true);
        if (powerStatus && powerStatus->getHasBattery())
            s->battery = std::min<uint8_t>(powerStatus->getBatteryChargePercent(), 100);
        s->charging = powerStatus && powerStatus->getIsCharging();
        s->nodesOnline = nodeDB->getNumOnlineMeshNodes();
        strlcpy(s->preset, DisplayFormatters::getModemPresetDisplayName(config.lora.modem_preset, false, config.lora.use_preset),
                sizeof(s->preset));
        post(UiEvent::StatusUpdate, s);
    }

    void pushNodes()
    {
        auto *rows = new std::vector<pagerui::NodeRow>();
        const uint32_t now = getTime();
        std::vector<const meshtastic_NodeInfoLite *> heard;
        for (size_t i = 0; i < nodeDB->getNumMeshNodes(); i++) {
            const meshtastic_NodeInfoLite *n = nodeDB->getMeshNodeByIndex(i);
            if (n && n->num != nodeDB->getNodeNum())
                heard.push_back(n);
        }
        std::sort(heard.begin(), heard.end(), [](auto *a, auto *b) { return a->last_heard > b->last_heard; });
        for (size_t i = 0; i < heard.size() && i < 24; i++) {
            const meshtastic_NodeInfoLite *n = heard[i];
            pagerui::NodeRow r;
            r.num = n->num;
            if (nodeInfoLiteHasUser(n)) {
                strlcpy(r.shortName, n->short_name, sizeof(r.shortName));
                strlcpy(r.longName, n->long_name, sizeof(r.longName));
            } else {
                snprintf(r.longName, sizeof(r.longName), "!%08x", (unsigned)n->num);
            }
            r.secsAgo = now > n->last_heard ? now - n->last_heard : 0;
            r.snr = n->snr;
            rows->push_back(r);
        }
        post(UiEvent::Nodes, rows);
    }

    void pushChannels()
    {
        auto *list = new std::vector<pagerui::Channel>();
        for (uint8_t i = 0; i < channels.getNumChannels(); i++) {
            if (channels.getByIndex(i).role == meshtastic_Channel_Role_DISABLED)
                continue;
            pagerui::Channel c;
            c.index = i;
            strlcpy(c.name, channels.getName(i), sizeof(c.name));
            list->push_back(c);
        }
        post(UiEvent::Channels, list);
    }

    CallbackObserver<PagerUiSync, const InputEvent *> inputObserver =
        CallbackObserver<PagerUiSync, const InputEvent *>(this, &PagerUiSync::onInput);
    CallbackObserver<PagerUiSync, const meshtastic_MeshPacket *> textObserver =
        CallbackObserver<PagerUiSync, const meshtastic_MeshPacket *>(this, &PagerUiSync::onText);
    bool inputAttached = false, textAttached = false;
    uint32_t lastStatusMs = 0, lastNodesMs = 0, lastChannelsMs = 0;
};

// Light sleep stops the UI task mid-frame, so only the backlight is touched
// here.
struct SleepHook {
    int onSleep(void *)
    {
        if (tft)
            tft->setBrightness(0);
        return 0;
    }
    int onWake(esp_sleep_wakeup_cause_t)
    {
        if (tft && displayAwake)
            tft->setBrightness(backlightFor(pagerui::settings().brightness));
        return 0;
    }
    CallbackObserver<SleepHook, void *> sleepObserver = CallbackObserver<SleepHook, void *>(this, &SleepHook::onSleep);
    CallbackObserver<SleepHook, esp_sleep_wakeup_cause_t> wakeObserver =
        CallbackObserver<SleepHook, esp_sleep_wakeup_cause_t>(this, &SleepHook::onWake);
};

} // namespace

void tftSetup(void)
{
    tft = new PagerPanel();
    spiLock->lock();
    tft->init();
    tft->fillScreen(0);
    spiLock->unlock();

    lv_init();
    lv_tick_set_cb([]() -> uint32_t { return millis(); });
    lv_display_t *disp = lv_display_create(SCREEN_W, SCREEN_H);
    const uint32_t bufSize = SCREEN_W * BUFFER_ROWS * sizeof(uint16_t);
    void *buf = heap_caps_aligned_alloc(64, bufSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!buf) {
        LOG_ERROR("PagerUi: no memory for the draw buffer");
        return;
    }
    lv_display_set_buffers(disp, buf, nullptr, bufSize, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    lv_display_set_flush_cb(disp, flush);

    toUi = xQueueCreate(24, sizeof(UiEvent));
    toMesh = xQueueCreate(4, sizeof(Outgoing *));
    syncThread = new PagerUiSync();

    const pagerui::Settings settings = loadSettings();
    pagerui::init(&host, settings);
    tft->setBrightness(backlightFor(settings.brightness));

    pagerplayer::begin([](const pagerui::PlayerState &state) { post(UiEvent::Player, new pagerui::PlayerState(state)); },
                       [](std::vector<std::string> *names) { post(UiEvent::Tracks, names); },
                       []() {
                           syncThread->setIntervalFromNow(0);
                           concurrency::mainDelay.interrupt();
                       });

    static SleepHook sleepHook;
    sleepHook.sleepObserver.observe(&notifyLightSleep);
    sleepHook.wakeObserver.observe(&notifyLightSleepEnd);

    xTaskCreatePinnedToCore(uiTask, "pagerui", 16384, nullptr, 1, nullptr, 0);
    LOG_INFO("PagerUi started");
}

#endif
