#include "lcd.h"
#include "lcd_font.h"
#include "lcd_font_xl.h"
#ifdef HAVE_ASR
#include "lcd_font_asr.h" // (with the ASR-10 effects: see asr.c)
#endif
#include <stdio.h>
#include <string.h>

uint32_t lcd_bg = 0x408cfa, lcd_fg = 0xe6f0fa;
int lcd_layout = LAYOUT_DEFAULT;
int lcd_look = LOOK_MPC;
static int scheme; // the one chosen, for LOOK_MPC

// The ASR-10 purple LCD module, as the emulator shows it: pale dots on a purple backlight.
#define ASR_TEXT 0xeceab8
#define ASR_BACK 0x8f68ee // the backlight's middle: what drawing in LCD_BG clears to
static const uint32_t ASR_CORNER[4] = {0x8d66ee, 0xab6cf3, 0x6e6ae7, 0x9b66ee}; // top left, top right, bottom left, bottom right

const char *lcd_layout_name(int i) {
    static const char *const NAMES[LAYOUTS] = {"DEFAULT", "2000XL"};
    return i >= 0 && i < LAYOUTS ? NAMES[i] : "";
}

static const unsigned char NOTE_GLYPH[7] = {0x02, 0x02, 0x02, 0x02, 0x0e, 0x1e, 0x0c};

// A character's seven rows of dots, in the layout's letters.
static const unsigned char *glyph_rows(char c) {
    if (c == LCD_NOTE) return NOTE_GLYPH;
    int index = (unsigned char)c - 32;
    if (index < 0 || index >= 95) return 0;
    return lcd_layout == LAYOUT_2000XL ? LCD_FONT_XL[index] : LCD_FONT[index];
}

static const struct {
    const char *name;
    uint32_t bg, fg;
} SCHEMES[SCREEN_SCHEMES] = {
    {"MPC3000 BLUE", 0x408cfa, 0xe6f0fa},
    {"MPC60 GREEN", 0x86cf74, 0x0e220c},
    {"MPC1000 GREEN", 0xa9c652, 0x1c2a12}, // the yellow-green backlight, near-black dots
    {"MPC4000", 0xc9d5c4, 0x26312c},       // grey-green white
    {"MPC2000", 0xd9b67e, 0x3a2918},       // amber
    {"BLACK/RED", 0x000000, 0xff2a1a},
    {"RED/BLACK", 0xd42a1e, 0x000000},
    {"FAIRLIGHT", 0x000000, 0x36ff6a},     // green on black
};

const char *lcd_scheme_name(int i) {
    return i >= 0 && i < SCREEN_SCHEMES ? SCHEMES[i].name : "";
}

void lcd_set_scheme(int i) {
    if (i < 0 || i >= SCREEN_SCHEMES) i = 0;
    scheme = i;
    if (lcd_look == LOOK_MPC) lcd_bg = SCHEMES[i].bg, lcd_fg = SCHEMES[i].fg;
}

void lcd_set_look(int look) {
    lcd_look = look == LOOK_ASR ? LOOK_ASR : LOOK_MPC;
    if (lcd_look == LOOK_ASR) lcd_bg = ASR_BACK, lcd_fg = ASR_TEXT;
    else lcd_bg = SCHEMES[scheme].bg, lcd_fg = SCHEMES[scheme].fg;
}

static uint32_t mix(uint32_t a, uint32_t b, int num, int den) { // a to b, num/den of the way
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int x = (int)(a >> sh & 255), y = (int)(b >> sh & 255);
        out |= (uint32_t)(x + (y - x) * num / den) << sh;
    }
    return out;
}

void lcd_backlight(struct ui *u) {
    if (lcd_look != LOOK_ASR) return;
    for (int y = 0; y < UI_H; y++) {
        uint32_t l = mix(ASR_CORNER[0], ASR_CORNER[2], y, UI_H - 1), r = mix(ASR_CORNER[1], ASR_CORNER[3], y, UI_H - 1);
        for (int x = 0; x < UI_W; x++) u->px[y * UI_W + x] = mix(l, r, x, UI_W - 1);
    }
}

// The ASR module's letter for c, or 0 where the MPC's is drawn: its places for ! # % ( ) : ; [ ] &
// hold numbers with a decimal point, not those signs; its < and > look like brackets.
static const unsigned char *asr_rows(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
#ifdef HAVE_ASR
    if (c < 0x20 || c > 0x5f || strchr("!#%():;[]&<>", c)) return 0;
    return LCD_FONT_ASR[c - 0x20];
#else
    return 0;
#endif
}

void lcd_dot(struct ui *u, int x, int y, uint32_t color) {
    if (x < 0 || y < 0 || x + 1 >= UI_W || y + 1 >= UI_H) return;
    u->px[y * UI_W + x] = u->px[y * UI_W + x + 1] = color;
    u->px[(y + 1) * UI_W + x] = u->px[(y + 1) * UI_W + x + 1] = color;
}

// Tests: with lcd_ink_check set, lcd_ink_hits counts what is drawn onto ink of its own colour:
// a letter over another letter or a line, a light bar over letters or over another bar.
int lcd_ink_check, lcd_ink_hits;

void lcd_fill(struct ui *u, int x, int y, int w, int h, uint32_t color) {
    if (lcd_ink_check && w > 2 && h > 2 && color == lcd_fg) { // a light bar laid over letters or over another bar
        int hit = 0;
        for (int r = y < 0 ? 0 : y; r < y + h && r < UI_H && !hit; r++)
            for (int c = x < 0 ? 0 : x; c < x + w && c < UI_W && !hit; c++) hit = u->px[r * UI_W + c] == color;
        lcd_ink_hits += hit;
    }
    for (int r = y < 0 ? 0 : y; r < y + h && r < UI_H; r++)
        for (int c = x < 0 ? 0 : x; c < x + w && c < UI_W; c++) u->px[r * UI_W + c] = color;
}

// Where a row of letters is, in pixels down. The key row is always at the top. A page that
// writes on every row sets the rows under it closer and lower on the 2000XL layout (lcd_rows), so
// row 1 clears its tabs, which reach four pixels into it.
static int rows_off, rows_pitch = CELL_H;

void lcd_rows(int off, int pitch) {
    rows_off = off, rows_pitch = pitch;
}

int lcd_row_y(int row) {
    return row <= KEY_ROW ? row * CELL_H : rows_off + row * rows_pitch;
}

void lcd_char(struct ui *u, int col, int row, char c, uint32_t color) {
    lcd_glyph(u, LCD_X + col * CELL_W, lcd_row_y(row), c, color);
}

static int inked(const struct ui *u, int x, int y, uint32_t color) {
    if (lcd_look == LOOK_ASR && color != lcd_fg) return 0; // its backlight has the background's colour in places
    return x >= 0 && y >= 0 && x < UI_W && y < UI_H && u->px[y * UI_W + x] == color;
}

void lcd_glyph(struct ui *u, int x0, int y0, char c, uint32_t color) {
    const unsigned char *a = lcd_look == LOOK_ASR ? asr_rows(c) : 0;
    int hit = 0;
    if (a) { // the module's 8 x 16 cell, its pixels one for one: the glyph's rows 1-14 over the MPC letter's 14
        // The ASR Q uses the last scanline. Fit its tail inside the 15-pixel XL
        // row so the next highlight cannot overwrite it.
        if (rows_pitch == 15 && a[15] && !a[0]) y0--;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 8; x++)
                if (a[y] >> x & 1) hit |= lcd_ink_check && inked(u, x0 + 1 + x, y0 - 1 + y, color), lcd_fill(u, x0 + 1 + x, y0 - 1 + y, 1, 1, color);
        lcd_ink_hits += hit;
        return;
    }
    const unsigned char *g = glyph_rows(c);
    if (!g) return;
    for (int y = 0; y < 7; y++)
        for (int x = 0; x < 5; x++)
            if (g[y] & (0x10 >> x)) hit |= lcd_ink_check && inked(u, x0 + x * 2, y0 + y * 2, color), lcd_dot(u, x0 + x * 2, y0 + y * 2, color);
    lcd_ink_hits += hit;
}

void lcd_small_text(struct ui *u, int x0, int y0, const char *s, uint32_t color) {
    for (; *s; s++, x0 += 6) {
        const unsigned char *g = glyph_rows(*s);
        if (!g) continue;
        for (int y = 0; y < 7; y++)
            for (int x = 0; x < 5; x++)
                if ((g[y] & (0x10 >> x)) && x0 + x < UI_W && y0 + y < UI_H && x0 + x >= 0 && y0 + y >= 0)
                    u->px[(y0 + y) * UI_W + x0 + x] = color;
    }
}

#define XL_KEY_Y ((XL_TAB_H - 14) / 2)

void lcd_clear_keys(struct ui *u) {
    lcd_fill(u, 0, 0, UI_W, lcd_layout == LAYOUT_2000XL ? XL_TAB_H : CELL_H, LCD_BG);
}

void lcd_text(struct ui *u, int col, int row, const char *s) {
    size_t n = strlen(s);
    // The MPC2000XL layout: a function key's <Name> is a tab, as on its F keys.
    if (lcd_layout == LAYOUT_2000XL && row == KEY_ROW && n > 2 && s[0] == '<' && s[n - 1] == '>') {
        char label[LCD_COLS + 1];
        snprintf(label, sizeof label, "%.*s", (int)n - 2, s + 1);
        lcd_tab(u, col, (int)n, label, 0);
        return;
    }
    // Directional labels (<<Page, Page>>) share the tab lettering baseline.
    int y = lcd_layout == LAYOUT_2000XL && row == KEY_ROW ? XL_KEY_Y : lcd_row_y(row);
    lcd_text_y(u, col, y, s);
}

void lcd_box(struct ui *u, int x, int y, int w, int h) {
    lcd_fill(u, x, y, w, 2, LCD_FG);
    lcd_fill(u, x, y + h - 2, w, 2, LCD_FG);
    lcd_fill(u, x, y, 2, h, LCD_FG);
    lcd_fill(u, x + w - 2, y, 2, h, LCD_FG);
}

void lcd_dotted(struct ui *u, int x, int y, int w) {
    for (int i = 0; i + 2 <= w; i += 4) lcd_fill(u, x + i, y, 2, 2, LCD_FG);
}

void lcd_tab(struct ui *u, int col, int n, const char *label, int filled) {
    if (col + n > LCD_COLS) n = LCD_COLS - col;
    int x = LCD_X + col * CELL_W - 2, w = n * CELL_W + 2, len = (int)strlen(label);
    if (len > n) len = n;
    int tx = LCD_X + col * CELL_W + (n - len) * CELL_W / 2;
    // Into the blank row under the keys, so the frame clears the letters.
    if (filled) lcd_fill(u, x, 0, w, XL_TAB_H, LCD_FG);
    else lcd_box(u, x, 0, w, XL_TAB_H);
    for (int i = 0; i < len; i++) lcd_glyph(u, tx + i * CELL_W, XL_KEY_Y, label[i], filled ? LCD_BG : LCD_FG);
}

void lcd_inverse(struct ui *u, int col, int row, const char *s) {
    int n = (int)strlen(s);
    if (lcd_layout == LAYOUT_2000XL && row == KEY_ROW && n > 2 && s[0] == '<' && s[n - 1] == '>') { // the page shown: a filled tab
        char label[LCD_COLS + 1];
        snprintf(label, sizeof label, "%.*s", n - 2, s + 1);
        lcd_tab(u, col, n, label, 1);
        return;
    }
    if (col + n > LCD_COLS) n = LCD_COLS - col;
    lcd_fill(u, LCD_X + col * CELL_W - 1, lcd_row_y(row) - 1, n * CELL_W, row <= KEY_ROW ? CELL_H : rows_pitch, LCD_FG); // no lower than its row
    for (int i = 0; i < n; i++) lcd_char(u, col + i, row, s[i], LCD_BG);
}

void lcd_center(struct ui *u, int row, const char *s) {
    int n = (int)strlen(s);
    lcd_text(u, n < LCD_COLS ? (LCD_COLS - n) / 2 : 0, row, s);
}

void lcd_text_y(struct ui *u, int col, int y, const char *s) {
    for (; *s && col < LCD_COLS; s++, col++) lcd_glyph(u, LCD_X + col * CELL_W, y, *s, LCD_FG);
}

void lcd_rule(struct ui *u, int row, const char *title) {
    lcd_rule_y(u, lcd_row_y(row), title);
}

void lcd_rule_y(struct ui *u, int y, const char *title) {
    // A title too long for the row is cut to it: the letters are never made smaller. (Pages
    // word their titles to fit.)
    char cut[LCD_COLS + 1];
    snprintf(cut, sizeof cut, "%s", title ? title : "");
    int n = (int)strlen(cut), pad = n + 2 <= LCD_COLS; // a space each side, where there is room
    if (lcd_layout == LAYOUT_2000XL) lcd_dotted(u, 0, y + 7, UI_W); // a dotted line, the title on it
    else
        for (int c = 0; c < LCD_COLS; c++) lcd_glyph(u, LCD_X + c * CELL_W, y, '=', LCD_FG);
    if (!n) return;
    int col = (LCD_COLS - n - 2 * pad) / 2;
    lcd_fill(u, LCD_X + col * CELL_W, y, (n + 2 * pad) * CELL_W, CELL_H - 1, LCD_BG); // the letters' 14 rows and one over
    lcd_text_y(u, col + pad, y, cut);
}


void lcd_art(struct ui *u, int x, int y, const char *const *rows, int n) {
    for (int r = 0; r < n; r++)
        for (int c = 0; rows[r][c]; c++)
            if (rows[r][c] == '#') lcd_dot(u, x + c * 2, y + r * 2, LCD_FG);
}

void lcd_line(struct ui *u, int x0, int y0, int x1, int y1) { // in pixels, drawn in 2x2 dots
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1, n = (dx > dy ? dx : dy) / 2;
    if (n < 1) n = 1;
    for (int i = 0; i <= n; i++) lcd_dot(u, (x0 + (x1 - x0) * i / n) & ~1, (y0 + (y1 - y0) * i / n) & ~1, LCD_FG);
}

const char *const LCD_ART_CARD[16] = { // a floppy, as the XL draws its disk, with SD on its label
    "##############..", "#.##########.#..", "#.#......#.#.##.", "#.#......#.#..##", "#.##########...#",
    "#..............#", "#.############.#", "#.#..........#.#", "#.#.###.##...#.#", "#.#.#...#.#..#.#",
    "#.#.###.#.#..#.#", "#.#...#.#.#..#.#", "#.#.###.##...#.#", "#.#..........#.#", "#.############.#",
    "################"};
const char *const LCD_ART_MPC[14] = { // the MPC: its screen, a knob, the pads
    "##############", "#............#", "#.########...#", "#.#......#.#.#", "#.########...#", "#............#",
    "#.##...#.#.#.#", "#.##.........#", "#......#.#.#.#", "#.##.........#", "#.##...#.#.#.#", "#............#",
    "#............#", "##############"};
const char *const LCD_ART_ARROW[11] = {
    "......#.....", "......##....", "......#.#...", "#######..#..", "#.........#.", "#..........#",
    "#.........#.", "#######..#..", "......#.#...", "......##....", "......#....."};
const char *const LCD_ART_METRO[21] = { // the XL's metronome: its weight out to the left, on its base
    ".......###......", "......#...#.....", "#.....#...#.....", ".##..#.....#....", "#..##......#....",
    "#..##......#....", ".####......#....", "...##.......#...", "...###......#...", "...#.#......#...",
    "...#..#.....#...", "..#...#......#..", "..#....#.....#..", "..#.....#....#..", "..#.....#....#..",
    "..############..", ".###############", ".#.............#", ".#.............#", ".#.............#",
    ".###############"};
