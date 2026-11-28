#include "configuration.h"

#if HAS_PAGER_UI

#include "PagerPlayer.h"

#include "SPILock.h"
#include "Throttle.h"
#include "concurrency/LockGuard.h"
#include "main.h"

#include <AudioFileSource.h>
#include <AudioFileSourceBuffer.h>
#include <AudioGeneratorAAC.h>
#include <AudioGeneratorFLAC.h>
#include <AudioGeneratorMP3.h>
#include <AudioGeneratorOpus.h>
#include <AudioGeneratorWAV.h>
#include <SD.h>
#include <algorithm>

// Defined beside the codec in the variant: AudioBoard.h cannot share a translation unit with main.h.
void pagerSetVolume(uint8_t percent);

namespace pagerplayer
{
namespace
{

constexpr size_t MAX_TRACKS = 200;
constexpr int SCAN_DEPTH = 2;
constexpr uint32_t REPORT_MS = 500;
constexpr uint32_t FIRST_SCAN_MS = 5000;

// The SD card shares its SPI bus with the radio and the display.
class LockedFile : public AudioFileSource
{
  public:
    bool open(const char *path) override
    {
        concurrency::LockGuard g(spiLock);
        file = SD.open(path, FILE_READ);
        size = file ? file.size() : 0;
        return (bool)file;
    }
    uint32_t read(void *data, uint32_t len) override
    {
        concurrency::LockGuard g(spiLock);
        return file.read((uint8_t *)data, len);
    }
    bool seek(int32_t pos, int dir) override
    {
        concurrency::LockGuard g(spiLock);
        return file.seek(pos, dir == SEEK_SET ? SeekSet : dir == SEEK_CUR ? SeekCur : SeekEnd);
    }
    bool close() override
    {
        concurrency::LockGuard g(spiLock);
        file.close();
        return true;
    }
    bool isOpen() override { return (bool)file; }
    uint32_t getSize() override { return size; }
    uint32_t getPos() override { return file.position(); }

  private:
    File file;
    uint32_t size = 0;
};

struct Command {
    pagerui::PlayerCmd cmd;
    int arg;
};

QueueHandle_t commands = nullptr;
StateFn stateFn = nullptr;
TracksFn tracksFn = nullptr;
WakeFn wakeMain = nullptr;

std::vector<std::string> paths;
pagerui::PlayerState state, reported;
AudioGenerator *generator = nullptr;
AudioFileSourceBuffer *buffer = nullptr;
LockedFile *file = nullptr;
AudioOutputI2S *output = nullptr;
bool seekable = false;
uint32_t elapsedMs = 0, lastTickMs = 0, lastReportMs = 0;

// Requests from the player task, carried out by serviceMainThread().
volatile bool wantOutput = false, haveOutput = false, wantAmp = false;
volatile uint8_t wantVolume = 60;
bool ampOn = false;
uint8_t appliedVolume = 255;

std::string extensionOf(const std::string &path)
{
    const size_t dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    return ext;
}

bool playable(const std::string &path)
{
    const std::string ext = extensionOf(path);
    return ext == "mp3" || ext == "flac" || ext == "wav" || ext == "opus" || ext == "aac";
}

void scanDir(const std::string &path, int depth)
{
    std::vector<std::string> subdirs;
    {
        concurrency::LockGuard g(spiLock);
        File dir = SD.open(path.c_str());
        if (!dir || !dir.isDirectory())
            return;
        for (File entry = dir.openNextFile(); entry && paths.size() < MAX_TRACKS; entry = dir.openNextFile()) {
            const std::string full = entry.path();
            const bool isDir = entry.isDirectory();
            entry.close();
            const size_t slash = full.rfind('/');
            if (full.size() > slash + 1 && full[slash + 1] == '.')
                continue;
            if (isDir)
                subdirs.push_back(full);
            else if (playable(full))
                paths.push_back(full);
        }
        dir.close();
    }
    if (depth < SCAN_DEPTH)
        for (const auto &sub : subdirs)
            scanDir(sub, depth + 1);
}

void scan()
{
    paths.clear();
    bool present;
    {
        concurrency::LockGuard g(spiLock);
        present = SD.cardType() != CARD_NONE;
    }
    if (present)
        scanDir("/", 0);
    std::sort(paths.begin(), paths.end());
    auto *names = new std::vector<std::string>();
    for (const auto &p : paths)
        names->push_back(p.substr(p.rfind('/') + 1));
    LOG_INFO("PagerPlayer: %u tracks", (unsigned)paths.size());
    tracksFn(names);
}

void report(bool force = false)
{
    state.volume = wantVolume;
    state.elapsedSec = elapsedMs / 1000;
    state.progress = file && file->getSize() ? (uint8_t)((uint64_t)file->getPos() * 100 / file->getSize()) : 0;
    if (!force && memcmp(&state, &reported, sizeof(state)) == 0)
        return;
    reported = state;
    stateFn(state);
}

void closeTrack()
{
    if (generator) {
        if (generator->isRunning())
            generator->stop();
        delete generator;
    }
    delete buffer;
    delete file;
    generator = nullptr;
    buffer = nullptr;
    file = nullptr;
}

bool acquireOutput()
{
    wantOutput = true;
    wantAmp = true;
    wakeMain();
    for (int i = 0; i < 200 && !haveOutput; i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    return haveOutput;
}

void stopAll()
{
    closeTrack();
    state.track = -1;
    state.playing = false;
    state.format[0] = 0;
    elapsedMs = 0;
    wantOutput = false;
    wantAmp = false;
    wakeMain();
}

bool openTrack(size_t index)
{
    closeTrack();
    if (index >= paths.size() || !acquireOutput())
        return false;
    const std::string ext = extensionOf(paths[index]);
    file = new LockedFile();
    if (!file->open(paths[index].c_str())) {
        closeTrack();
        return false;
    }
    buffer = new AudioFileSourceBuffer(file, 8192);
    if (ext == "mp3")
        generator = new AudioGeneratorMP3();
    else if (ext == "flac")
        generator = new AudioGeneratorFLAC();
    else if (ext == "wav")
        generator = new AudioGeneratorWAV();
    else if (ext == "opus")
        generator = new AudioGeneratorOpus();
    else
        generator = new AudioGeneratorAAC();
    if (!generator->begin(buffer, output)) {
        LOG_WARN("PagerPlayer: cannot play %s", paths[index].c_str());
        closeTrack();
        return false;
    }
    seekable = ext == "mp3";
    std::string label = ext;
    std::transform(label.begin(), label.end(), label.begin(), ::toupper);
    strlcpy(state.format, label.c_str(), sizeof(state.format));
    state.track = (int16_t)index;
    state.playing = true;
    elapsedMs = 0;
    lastTickMs = millis();
    wantAmp = true;
    wakeMain();
    return true;
}

// Move to another track. automatic: the current one just ended.
void advance(int dir, bool automatic)
{
    if (paths.empty()) {
        stopAll();
        return;
    }
    int next = state.track;
    for (size_t attempt = 0; attempt < paths.size(); attempt++) {
        if (state.shuffle && paths.size() > 1) {
            next = random(paths.size());
        } else {
            next += dir;
            if (next < 0 || next >= (int)paths.size()) {
                if (automatic && !state.repeat)
                    break;
                next = next < 0 ? (int)paths.size() - 1 : 0;
            }
        }
        if (openTrack(next))
            return;
    }
    stopAll();
}

void seekBy(int seconds)
{
    if (!seekable || !buffer || !file || elapsedMs < 1000)
        return;
    const int64_t bytesPerSec = (int64_t)file->getPos() * 1000 / elapsedMs;
    int64_t target = (int64_t)file->getPos() + bytesPerSec * seconds;
    target = std::max<int64_t>(0, std::min<int64_t>(target, file->getSize()));
    if (buffer->seek((int32_t)target, SEEK_SET)) {
        const int64_t moved = (int64_t)elapsedMs + seconds * 1000;
        elapsedMs = (uint32_t)std::max<int64_t>(0, moved);
    }
}

void handle(const Command &c)
{
    using pagerui::PlayerCmd;
    switch (c.cmd) {
    case PlayerCmd::Play:
        if (!openTrack(c.arg))
            stopAll();
        break;
    case PlayerCmd::Toggle:
        if (state.track < 0) {
            advance(1, false);
        } else {
            state.playing = !state.playing;
            lastTickMs = millis();
            wantAmp = state.playing;
            wakeMain();
        }
        break;
    case PlayerCmd::Next:
        advance(1, false);
        break;
    case PlayerCmd::Prev:
        advance(-1, false);
        break;
    case PlayerCmd::Seek:
        seekBy(c.arg);
        break;
    case PlayerCmd::Volume:
        wantVolume = (uint8_t)std::max(0, std::min(100, (int)wantVolume + c.arg));
        wakeMain();
        break;
    case PlayerCmd::Shuffle:
        state.shuffle = !state.shuffle;
        break;
    case PlayerCmd::Repeat:
        state.repeat = !state.repeat;
        break;
    case PlayerCmd::Rescan:
        stopAll();
        scan();
        break;
    }
    report();
}

void task(void *)
{
    vTaskDelay(pdMS_TO_TICKS(FIRST_SCAN_MS));
    scan();
    report(true);
    while (true) {
        const bool running = generator && state.playing;
        Command c;
        while (xQueueReceive(commands, &c, running ? 0 : pdMS_TO_TICKS(100)) == pdTRUE)
            handle(c);
        if (generator && state.playing) {
            const uint32_t now = millis();
            elapsedMs += now - lastTickMs;
            lastTickMs = now;
            if (!generator->loop())
                advance(1, true);
            vTaskDelay(1);
        }
        if (Throttle::hasElapsed(lastReportMs, REPORT_MS)) {
            lastReportMs = millis();
            report();
        }
    }
}

} // namespace

void begin(StateFn onState, TracksFn onTracks, WakeFn wake)
{
    stateFn = onState;
    tracksFn = onTracks;
    wakeMain = wake;
    commands = xQueueCreate(8, sizeof(Command));
    // Opus decoding needs a deep stack.
    xTaskCreatePinnedToCore(task, "pagerplayer", 24576, nullptr, 1, nullptr, 0);
}

void command(pagerui::PlayerCmd cmd, int arg)
{
    Command c{cmd, arg};
    if (commands)
        xQueueSend(commands, &c, 0);
}

void serviceMainThread()
{
    if (!audioThread)
        return;
    if (wantOutput && !haveOutput) {
        output = audioThread->claimOutput();
        output->SetOutputModeMono(true);
        ampOn = true;
        haveOutput = true;
    } else if (!wantOutput && haveOutput) {
        haveOutput = false;
        audioThread->releaseOutput();
        ampOn = false;
    }
    if (haveOutput && ampOn != wantAmp) {
        ampOn = wantAmp;
        audioThread->mediaAmp(ampOn);
    }
    if (appliedVolume != wantVolume) {
        appliedVolume = wantVolume;
        pagerSetVolume(appliedVolume);
    }
}

} // namespace pagerplayer

#endif
