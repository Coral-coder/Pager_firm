#if HAS_PAGER_UI

#include "Rain.h"

#include <cstdint>

LV_FONT_DECLARE(pagerui_font_rain_12)

namespace pagerui::rain
{
namespace
{

constexpr int32_t CELL_W = 12;
constexpr int32_t CELL_H = 14;
constexpr int32_t COLS = 40;
constexpr int32_t ROWS = 16;
constexpr uint32_t STEP_MS = 80;
// Half-width katakana U+FF66..U+FF9D, then the digits.
constexpr uint32_t GLYPHS = 56 + 10;

struct Cell {
    uint8_t glyph;
    uint8_t level; // 0 off, 1 dim, 2 green, 3 head
};

struct Drop {
    int16_t head;   // row of the leading glyph; negative while waiting to start
    uint8_t length; // rows from head to the end of the tail
    uint8_t every;  // advance once per this many steps
    uint8_t phase;
};

Cell cells[COLS][ROWS];
Drop drops[COLS];
lv_obj_t *obj = nullptr;
lv_timer_t *timer = nullptr;
uint32_t seed = 0x9E3779B9;

uint32_t rnd(uint32_t limit)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % limit;
}

void restart(Drop &d)
{
    d.head = -(int16_t)rnd(ROWS);
    d.length = 5 + rnd(8);
    d.every = 1 + rnd(3);
    d.phase = 0;
}

void setCell(int32_t col, int32_t row, uint8_t level, bool newGlyph)
{
    if (row < 0 || row >= ROWS)
        return;
    Cell &c = cells[col][row];
    if (newGlyph)
        c.glyph = rnd(GLYPHS);
    else if (c.level == level)
        return;
    c.level = level;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    a.x1 += col * CELL_W;
    a.y1 += row * CELL_H;
    a.x2 = a.x1 + CELL_W - 1;
    a.y2 = a.y1 + CELL_H - 1;
    lv_obj_invalidate_area(obj, &a);
}

void step(lv_timer_t *)
{
    for (int32_t col = 0; col < COLS; col++) {
        Drop &d = drops[col];
        if (++d.phase < d.every)
            continue;
        d.phase = 0;
        d.head++;
        setCell(col, d.head, 3, true);
        setCell(col, d.head - 1, 2, false);
        setCell(col, d.head - d.length / 2, 1, false);
        setCell(col, d.head - d.length, 0, false);
        if (d.head - d.length >= ROWS)
            restart(d);
    }
}

void draw(lv_event_t *e)
{
    static const uint32_t COLORS[4] = {0x000000, 0x0A6B2C, 0x00D050, 0xCCFFDD};
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t self;
    lv_obj_get_coords(obj, &self);
    const lv_area_t &clip = layer->_clip_area;

    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = &pagerui_font_rain_12;
    dsc.text_local = 1;

    int32_t c0 = LV_MAX(0, (clip.x1 - self.x1) / CELL_W), c1 = LV_MIN(COLS - 1, (clip.x2 - self.x1) / CELL_W);
    int32_t r0 = LV_MAX(0, (clip.y1 - self.y1) / CELL_H), r1 = LV_MIN(ROWS - 1, (clip.y2 - self.y1) / CELL_H);
    for (int32_t col = c0; col <= c1; col++) {
        for (int32_t row = r0; row <= r1; row++) {
            const Cell &c = cells[col][row];
            if (!c.level)
                continue;
            char text[4];
            if (c.glyph < 56) {
                uint32_t cp = 0xFF66 + c.glyph;
                text[0] = (char)0xEF;
                text[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                text[2] = (char)(0x80 | (cp & 0x3F));
                text[3] = 0;
            } else {
                text[0] = (char)('0' + c.glyph - 56);
                text[1] = 0;
            }
            dsc.text = text;
            dsc.color = lv_color_hex(COLORS[c.level]);
            lv_area_t a = {self.x1 + col * CELL_W, self.y1 + row * CELL_H, self.x1 + col * CELL_W + CELL_W - 1,
                           self.y1 + row * CELL_H + CELL_H - 1};
            lv_draw_label(layer, &dsc, &a);
        }
    }
}

void gone(lv_event_t *)
{
    if (timer)
        lv_timer_delete(timer);
    timer = nullptr;
    obj = nullptr;
}

} // namespace

lv_obj_t *create(lv_obj_t *parent)
{
    obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(obj, draw, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(obj, gone, LV_EVENT_DELETE, nullptr);
    for (int32_t col = 0; col < COLS; col++) {
        for (int32_t row = 0; row < ROWS; row++)
            cells[col][row] = {0, 0};
        restart(drops[col]);
    }
    timer = lv_timer_create(step, STEP_MS, nullptr);
    return obj;
}

void setRunning(bool running)
{
    if (!timer)
        return;
    if (running)
        lv_timer_resume(timer);
    else
        lv_timer_pause(timer);
}

} // namespace pagerui::rain

#endif
