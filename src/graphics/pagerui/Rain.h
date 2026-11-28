#pragma once

#include "lvgl.h"

// Falling-glyph background for the Matrix theme. One instance at a time.
namespace pagerui::rain
{
lv_obj_t *create(lv_obj_t *parent);
void setRunning(bool running);
} // namespace pagerui::rain
