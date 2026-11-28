#pragma once

#include "PagerUi.h"

#include <string>
#include <vector>

// SD-card music playback for the pager UI. Decoding runs on its own task; anything that touches
// I2C or the shared audio output is done from serviceMainThread().
namespace pagerplayer
{
using StateFn = void (*)(const pagerui::PlayerState &state);
using TracksFn = void (*)(std::vector<std::string> *names); // the receiver owns the vector
using WakeFn = void (*)();                                  // asks for serviceMainThread() soon

void begin(StateFn onState, TracksFn onTracks, WakeFn wakeMain);
void command(pagerui::PlayerCmd cmd, int arg); // any thread
void serviceMainThread();
} // namespace pagerplayer
