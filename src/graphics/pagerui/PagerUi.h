#pragma once

#include <cstddef>
#include <cstdint>

// Portable LVGL user interface for the T-LoRa Pager (480x222, wheel + keyboard,
// no touch). Single-threaded: every function here runs on the task that owns
// LVGL.
namespace pagerui
{

constexpr size_t MAX_TEXT = 200;
constexpr uint32_t BROADCAST = 0xFFFFFFFF;

enum class Key : uint8_t { Next, Prev, Press, Back, Cancel, Tab, Char };

enum class Theme : uint8_t { Stealth, Matrix };

struct Settings {
    Theme theme = Theme::Stealth;
    bool rain = true;
    bool showChat = true;
    bool showNodes = true;
    bool showPlayer = true;
    uint8_t brightness = 60; // percent
};

struct Status {
    uint32_t localEpoch = 0; // seconds, already in local time; 0 when the clock is not set
    uint8_t battery = 255;   // percent; 255 when there is no reading
    bool charging = false;
    uint16_t nodesOnline = 0;
    char preset[16] = "";
};

struct TextMessage {
    uint32_t peer = BROADCAST; // the other node for a direct message, BROADCAST
                               // for a channel message
    uint8_t channel = 0;
    uint32_t localEpoch = 0;
    char sender[26] = "";
    char text[MAX_TEXT + 1] = "";
};

struct NodeRow {
    uint32_t num = 0;
    char shortName[5] = "";
    char longName[26] = "";
    uint32_t secsAgo = 0;
    float snr = 0;
};

struct Channel {
    uint8_t index = 0;
    char name[12] = "";
};

struct PlayerState {
    int16_t track = -1; // index into the list given to onTracks; -1 when nothing is loaded
    bool playing = false;
    bool shuffle = false;
    bool repeat = false;
    uint8_t volume = 60;  // percent
    uint8_t progress = 0; // percent of the file read so far
    uint32_t elapsedSec = 0;
    char format[6] = "";
};

enum class PlayerCmd : uint8_t { Play, Toggle, Next, Prev, Seek, Volume, Shuffle, Repeat, Rescan };

class Host
{
  public:
    virtual ~Host() = default;
    virtual void sendText(uint32_t peer, uint8_t channel, const char *text) = 0;
    virtual void saveSettings(const Settings &settings) = 0;
    virtual void setBrightness(uint8_t percent) = 0;
    // arg: track index for Play, seconds for Seek, percent step for Volume.
    virtual void player(PlayerCmd cmd, int arg) = 0;
};

// Build the interface on the active LVGL screen. LVGL and its display must
// already exist.
void init(Host *host, const Settings &settings);

void onKey(Key key, char c = 0);
void onStatus(const Status &status);
void onText(const TextMessage &message);
void onNodes(const NodeRow *rows, size_t count);
void onChannels(const Channel *channels, size_t count);
void onTracks(const char *const *names, size_t count);
void onPlayerState(const PlayerState &state);

// Pause animations while the backlight is off.
void setActive(bool active);

const Settings &settings();

} // namespace pagerui
