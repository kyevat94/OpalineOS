/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * Kernel console. Every write goes to COM1 unchanged (UTF-8 bytes) and, when
 * a framebuffer and a font exist, is decoded from UTF-8 and drawn on screen
 * with the console font (assets/fonts/console.fnt, format in tools/gen_font.py).
 *
 * A block cursor shows where the next character goes. It is drawn by
 * inverting the cell (so drawing it twice removes it), hidden while text is
 * written, and blinks twice a second once the scheduler runs.
 *
 * The screen understands the escape sequences of the Linux console that
 * programs use through TERM=linux (the terminfo entry _pyrepl falls back on),
 * with VT100/xterm semantics:
 *   ESC [ n A / B / C / D   cursor up / down / right / left (default 1, stops at the edges)
 *   ESC [ r ; c H  (or f)   cursor to row r, column c (1-based, default 1)
 *   ESC [ n G / ESC [ n d   cursor to column n / to row n
 *   ESC [ n J               erase below (0), above (1) or the whole screen (2)
 *   ESC [ n K               erase to the end (0), from the start (1) or the whole line (2)
 *   ESC [ n @ / P / X       insert / delete / erase n cells at the cursor
 *   ESC [ ... m             colors and attributes: 0 1 22 7 27, 30-37 39 40-47 49 90-97 100-107,
 *                           38/48;5;n and 38/48;2;r;g;b (bold = the bright color, as on Linux)
 *   ESC [ ? 25 h / l        show / hide the cursor
 *   ESC [ s / u, ESC 7 / 8  save / restore the cursor (ESC 7 also saves the attributes)
 *   ESC M, ESC D, ESC E     reverse index (scrolls down at the top), index, next line
 * Other sequences (other modes, ESC ( B, OSC strings...) are consumed and ignored.
 * Text that reaches the last column wraps when the next character comes (deferred wrap).
 *
 * A program may take the screen (KDSETMODE KD_GRAPHICS, stage E8.3). From then on the console draws into a copy
 * of the screen (fb_shadow_enter), so it keeps all its state and what it shows, and what a program paints through
 * /dev/fb0 is not overdrawn. When the screen comes back (KD_TEXT, or the owner's process ends, or a panic) the
 * copy is put on the screen: the console is as it was, with what was written meanwhile.
 */
#include <opaline/console.h>
#include <opaline/errno.h>
#include <opaline/fb.h>
#include <opaline/panic.h>
#include <opaline/sched.h>
#include <opaline/serial.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>

#define MARGIN 16          /* pixels around the text area */
#define TAB_WIDTH 4
#define BLINK_MS 530
#define ESC_PARAMS 16

struct font_header {
    char magic[4];
    u16 version;
    u8 cell_w, cell_h, baseline, flags;
    u16 reserved;
    u32 count, codepoints_offset, bitmaps_offset;
    u8 reserved2[8];
} PACKED;

static struct {
    const u32 *codepoints;
    const u8 *bitmaps;
    u32 count, cell_w, cell_h, glyph_size;
    u32 replacement;           /* index of U+FFFD */
} font;

/* The 16 colors of SGR 30-37 / 90-97, tuned for the theme's dark background. */
static const u32 palette[16] = {
    0x1C2333, 0xF0606A, 0x5BD69A, 0xF5C451, 0x5AA9F7, 0xC792EA, 0x56C8D8, 0xA9B3C4,
    0x6B7385, 0xFF8A8F, 0x8BE8B8, 0xFFDB7A, 0x8CC4FF, 0xDDB3F5, 0x8BE3EE, 0xF2F4F8,
};

enum { ESC_NONE, ESC_START, ESC_CSI, ESC_SKIP1, ESC_OSC, ESC_OSC_ESC };

struct console_state {
    bool screen;
    u32 cols, rows, col, row;
    u32 def_fg, def_bg;        /* console_set_color / console_clear; SGR 0 goes back to them */
    u32 fg, bg;                /* current colors */
    i32 fg_base;               /* 0-7 when fg came from SGR 30-37 (bold makes it bright), else -1 */
    bool bold, reverse;
    u32 utf8_cp, utf8_need;    /* UTF-8 decoder state */
    bool cursor_drawn;         /* the cursor cell is currently inverted */
    bool cursor_on;            /* ESC [ ? 25 h / l */
    u32 cursor_col, cursor_row;
    u8 esc, priv;              /* escape sequence parser: state, private marker ('?'...) */
    u32 np, par[ESC_PARAMS];   /* CSI parameters (np >= 1; a missing one is 0) */
    u32 saved_col, saved_row, saved_fg, saved_bg;
    i32 saved_fg_base;
    bool saved_bold, saved_reverse, saved_attrs;
};

static struct console_state con = {
    .def_fg = COLOR_TEXT, .def_bg = COLOR_BACKGROUND, .fg = COLOR_TEXT, .bg = COLOR_BACKGROUND, .fg_base = -1,
    .cursor_on = true};

/* Dry run (console_dry_begin/end): writes only move the cursor; the state before it is kept here. */
static struct {
    bool on;
    struct console_state saved;
} dry;

/* A panic always draws, even if it interrupted a dry run. */
static bool dry_run(void) { return dry.on && !panic_in_progress(); }

/* ---- lock ------------------------------------------------------------------------ */

/* One writer at a time, so lines from different threads do not interleave.
   Skipped during a panic: the panicking code may have been interrupted while holding it. */
static spinlock_t lock = SPINLOCK_INIT;

u64 console_lock(void) { return panic_in_progress() ? irq_save() : spin_lock(&lock); }

void console_unlock(u64 flags) {
    if (panic_in_progress()) irq_restore(flags);
    else spin_unlock(&lock, flags);
}

/* ---- cursor ---------------------------------------------------------------------- */

static void cursor_toggle(void) {
    fb_invert(MARGIN + con.cursor_col * font.cell_w, MARGIN + con.cursor_row * font.cell_h, font.cell_w,
              font.cell_h);
    con.cursor_drawn = !con.cursor_drawn;
}

static void cursor_hide(void) {
    if (con.cursor_drawn) cursor_toggle();
}

static void cursor_show(void) {
    if (con.cursor_drawn || !con.cursor_on || !con.screen || panic_in_progress()) return;
    /* right after the last column the next character goes to the next line: show it there */
    u32 col = con.col, row = con.row;
    if (col >= con.cols) {
        if (row + 1 >= con.rows) return;
        col = 0;
        row++;
    }
    con.cursor_col = col;
    con.cursor_row = row;
    cursor_toggle();
}

/* ---- the screen taken by a program (E8.3) ---------------------------------------------- */

static struct {
    bool on;
    u64 owner;                 /* the process that took it (its pid) */
} gfx;

int console_set_graphics(bool on, u64 owner) {
    if (on && con.screen && !fb_shadow_alloc()) return -ENOMEM;   /* before the lock: it may take a while */
    u64 f = console_lock();
    if (on) {
        gfx.on = true;
        gfx.owner = owner;
        if (con.screen) fb_shadow_enter();
    } else if (gfx.on) {
        gfx.on = false;
        gfx.owner = 0;
        if (con.screen) fb_shadow_leave();
    }
    console_unlock(f);
    return 0;
}

bool console_graphics(void) { return gfx.on; }

/* The owner's process ended, however it ended: the console comes back. */
void console_graphics_owner_gone(u64 pid) {
    if (gfx.on && gfx.owner == pid) console_set_graphics(false, 0);
}

static u64 last_write_ms;

static void blink_thread(void *arg) {
    (void)arg;
    for (;;) {
        thread_sleep_ms(BLINK_MS);
        u64 f = console_lock();
        if (time_ms() - last_write_ms >= BLINK_MS) {   /* stay visible while text is being typed */
            if (con.cursor_drawn) cursor_hide();
            else cursor_show();
        }
        console_unlock(f);
    }
}

void console_start_cursor_blink(void) {
    if (!con.screen) return;
    struct thread *t = thread_create("cursor", blink_thread, NULL);
    if (t) thread_detach(t);
}

/* ---- text ------------------------------------------------------------------------- */

static i64 glyph_index(u32 cp) {
    u32 lo = 0, hi = font.count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (font.codepoints[mid] == cp) return mid;
        if (font.codepoints[mid] < cp) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

void console_init(const void *font_file, size_t size) {
    const struct font_header *h = font_file;
    if (!font_file || !fb.base || size < sizeof *h || memcmp(h->magic, "OPFN", 4) || h->version != 1) {
        con.screen = false;
        return;
    }
    font.codepoints = (const u32 *)((const u8 *)font_file + h->codepoints_offset);
    font.bitmaps = (const u8 *)font_file + h->bitmaps_offset;
    font.count = h->count;
    font.cell_w = h->cell_w;
    font.cell_h = h->cell_h;
    font.glyph_size = font.cell_w * font.cell_h;
    if (h->bitmaps_offset + (u64)font.count * font.glyph_size > size) return;
    i64 r = glyph_index(0xFFFD);
    font.replacement = r < 0 ? 0 : (u32)r;

    con.cols = (fb.width - 2 * MARGIN) / font.cell_w;
    con.rows = (fb.height - 2 * MARGIN) / font.cell_h;
    con.screen = con.cols > 0 && con.rows > 0;
    console_clear(con.def_bg);
}

bool console_has_screen(void) { return con.screen; }

void console_get_size(u32 *cols, u32 *rows) {
    *cols = con.screen ? con.cols : 80;
    *rows = con.screen ? con.rows : 25;
}

void console_get_cursor(u32 *col, u32 *row) {
    *col = con.col;
    *row = con.row;
}

void console_clear(u32 background) {
    con.def_bg = con.bg = background;
    con.col = con.row = 0;
    con.cursor_drawn = false;   /* wiped together with the screen */
    if (con.screen) fb_fill(0, 0, fb.width, fb.height, background);
}

void console_set_color(u32 fg) {
    con.def_fg = con.fg = fg;
    con.fg_base = -1;
}

/* ---- cells (nothing is drawn in a dry run) --------------------------------------- */

static void fill_cells(u32 col, u32 row, u32 n) {   /* n cells from (col, row) in the background color */
    if (dry_run() || col >= con.cols || row >= con.rows) return;
    n = MIN(n, con.cols - col);
    fb_fill(MARGIN + col * font.cell_w, MARGIN + row * font.cell_h, n * font.cell_w, font.cell_h, con.bg);
}

static void fill_rows(u32 row, u32 n) {
    if (dry_run() || row >= con.rows) return;
    n = MIN(n, con.rows - row);
    fb_fill(MARGIN, MARGIN + row * font.cell_h, con.cols * font.cell_w, n * font.cell_h, con.bg);
}

/* Moves `n` cells of the cursor's row from column `from` to column `to`. */
static void move_cells(u32 to, u32 from, u32 n) {
    if (dry_run() || !n) return;
    u32 y = MARGIN + con.row * font.cell_h;
    fb_move(MARGIN + to * font.cell_w, y, MARGIN + from * font.cell_w, y, n * font.cell_w, font.cell_h);
}

static void line_feed(void) {
    if (++con.row < con.rows) return;
    con.row = con.rows - 1;
    if (dry_run()) return;
    fb_scroll_up(MARGIN, con.rows * font.cell_h, font.cell_h);
    fill_rows(con.row, 1);
}

static void newline(void) {
    con.col = 0;
    line_feed();
}

static void reverse_index(void) {   /* ESC M: up one row; at the top the screen moves down */
    if (con.row > 0) {
        con.row--;
        return;
    }
    if (dry_run()) return;
    fb_move(MARGIN, MARGIN + font.cell_h, MARGIN, MARGIN, con.cols * font.cell_w, (con.rows - 1) * font.cell_h);
    fill_rows(0, 1);
}

static void draw_codepoint(u32 cp);

/* ---- escape sequences -------------------------------------------------------------- */

static u32 color256(u32 n) {
    if (n < 16) return palette[n];
    if (n < 232) {
        static const u8 level[6] = {0, 95, 135, 175, 215, 255};
        n -= 16;
        return (u32)level[n / 36] << 16 | (u32)level[n / 6 % 6] << 8 | level[n % 6];
    }
    u32 g = 8 + 10 * (MIN(n, 255u) - 232);
    return g << 16 | g << 8 | g;
}

/* 38/48 ; 5 ; n  or  38/48 ; 2 ; r ; g ; b, starting at parameter i; returns the last one used. */
static u32 extended_color(u32 i, u32 *out) {
    if (i + 2 < con.np && con.par[i + 1] == 5) {
        *out = color256(con.par[i + 2]);
        return i + 2;
    }
    if (i + 4 < con.np && con.par[i + 1] == 2) {
        *out = MIN(con.par[i + 2], 255u) << 16 | MIN(con.par[i + 3], 255u) << 8 | MIN(con.par[i + 4], 255u);
        return i + 4;
    }
    return con.np;   /* malformed: ignore the rest */
}

static void sgr(void) {
    for (u32 i = 0; i < con.np; i++) {
        u32 p = con.par[i];
        if (p == 0) {
            con.fg = con.def_fg;
            con.bg = con.def_bg;
            con.fg_base = -1;
            con.bold = con.reverse = false;
        } else if (p == 1) con.bold = true;
        else if (p == 22) con.bold = false;
        else if (p == 7) con.reverse = true;
        else if (p == 27) con.reverse = false;
        else if (p >= 30 && p <= 37) con.fg = palette[p - 30], con.fg_base = (i32)(p - 30);
        else if (p == 38) i = extended_color(i, &con.fg), con.fg_base = -1;
        else if (p == 39) con.fg = con.def_fg, con.fg_base = -1;
        else if (p >= 40 && p <= 47) con.bg = palette[p - 40];
        else if (p == 48) i = extended_color(i, &con.bg);
        else if (p == 49) con.bg = con.def_bg;
        else if (p >= 90 && p <= 97) con.fg = palette[p - 90 + 8], con.fg_base = -1;
        else if (p >= 100 && p <= 107) con.bg = palette[p - 100 + 8];
        /* anything else (faint, italic, underline, blink...) has no look here */
    }
}

static void save_cursor(bool attributes) {
    con.saved_col = con.col;
    con.saved_row = con.row;
    if (!attributes) return;
    con.saved_attrs = true;
    con.saved_fg = con.fg;
    con.saved_bg = con.bg;
    con.saved_fg_base = con.fg_base;
    con.saved_bold = con.bold;
    con.saved_reverse = con.reverse;
}

static void restore_cursor(bool attributes) {
    con.col = MIN(con.saved_col, con.cols - 1);
    con.row = MIN(con.saved_row, con.rows - 1);
    if (!attributes || !con.saved_attrs) return;   /* nothing saved yet: the attributes stay */
    con.fg = con.saved_fg;
    con.bg = con.saved_bg;
    con.fg_base = con.saved_fg_base;
    con.bold = con.saved_bold;
    con.reverse = con.saved_reverse;
}

static void csi(u8 final) {
    u32 p0 = con.par[0], n = p0 ? p0 : 1, p1 = con.np > 1 ? con.par[1] : 0;
    if (con.priv) {
        if (con.priv == '?' && p0 == 25 && (final == 'h' || final == 'l')) con.cursor_on = final == 'h';
        return;   /* other private modes (keypad, bracketed paste, cursor shape...) do nothing */
    }
    u32 c = MIN(con.col, con.cols - 1);   /* a pending wrap ends: the cursor is in the last column */
    switch (final) {
    case 'A': con.col = c; con.row = con.row >= n ? con.row - n : 0; break;
    case 'B': con.col = c; con.row = MIN(con.row + n, con.rows - 1); break;
    case 'C': con.col = MIN(c + n, con.cols - 1); break;
    case 'D': con.col = c >= n ? c - n : 0; break;
    case 'G':
    case '`': con.col = MIN(n, con.cols) - 1; break;
    case 'd': con.col = c; con.row = MIN(n, con.rows) - 1; break;
    case 'H':
    case 'f':
        con.row = MIN(n, con.rows) - 1;
        con.col = MIN(p1 ? p1 : 1, con.cols) - 1;
        break;
    case 'J':
        if (p0 == 0) {
            fill_cells(c, con.row, con.cols - c);
            fill_rows(con.row + 1, con.rows);
        } else if (p0 == 1) {
            fill_rows(0, con.row);
            fill_cells(0, con.row, c + 1);
        } else if (p0 == 2) {
            fill_rows(0, con.rows);
        }
        break;
    case 'K':
        if (p0 == 0) fill_cells(c, con.row, con.cols - c);
        else if (p0 == 1) fill_cells(0, con.row, c + 1);
        else if (p0 == 2) fill_cells(0, con.row, con.cols);
        break;
    case '@':   /* insert blank cells: the rest of the line moves right, what passes the edge is lost */
        n = MIN(n, con.cols - c);
        move_cells(c + n, c, con.cols - c - n);
        fill_cells(c, con.row, n);
        con.col = c;
        break;
    case 'P':   /* delete cells: the rest of the line moves left, blanks come in at the end */
        n = MIN(n, con.cols - c);
        move_cells(c, c + n, con.cols - c - n);
        fill_cells(con.cols - n, con.row, n);
        con.col = c;
        break;
    case 'X': fill_cells(c, con.row, n); con.col = c; break;
    case 'm': sgr(); break;
    case 's': save_cursor(false); break;
    case 'u': restore_cursor(false); break;
    default: break;
    }
}

static void escape_byte(u8 b) {
    if (b == 0x18 || b == 0x1A) {   /* CAN, SUB: the sequence is cancelled */
        con.esc = ESC_NONE;
        return;
    }
    switch (con.esc) {
    case ESC_START:
        con.esc = ESC_NONE;
        if (b == '[') {
            con.esc = ESC_CSI;
            con.priv = 0;
            con.np = 1;
            con.par[0] = 0;
        } else if (b == ']') con.esc = ESC_OSC;
        else if (b >= 0x20 && b <= 0x2F) con.esc = ESC_SKIP1;   /* ESC ( B and the like: one more byte */
        else if (b == 0x1B) con.esc = ESC_START;
        else if (b == '7') save_cursor(true);
        else if (b == '8') restore_cursor(true);
        else if (b == 'M') reverse_index();
        else if (b == 'D') line_feed();
        else if (b == 'E') newline();
        break;
    case ESC_CSI:
        if (b == 0x1B) con.esc = ESC_START;
        else if (b < 0x20) draw_codepoint(b);   /* control characters inside a sequence still act */
        else if (b >= '0' && b <= '9') {
            u32 *p = &con.par[con.np - 1];
            *p = *p >= 100000 ? *p : *p * 10 + (b - '0');
        } else if (b == ';' || b == ':') {
            if (con.np < ESC_PARAMS) con.par[con.np++] = 0;
        } else if (b >= 0x3C && b <= 0x3F) con.priv = b;
        else if (b >= 0x40 && b <= 0x7E) {
            con.esc = ESC_NONE;
            csi(b);
        } else if (b >= 0x80) con.esc = ESC_NONE;
        break;   /* intermediate bytes (0x20-0x2F) are ignored */
    case ESC_OSC:   /* an operating system command (window title...): up to BEL or ESC \ */
        if (b == 0x07) con.esc = ESC_NONE;
        else if (b == 0x1B) con.esc = ESC_OSC_ESC;
        break;
    default:   /* ESC_SKIP1, ESC_OSC_ESC */
        con.esc = ESC_NONE;
        break;
    }
}

/* ---- characters --------------------------------------------------------------------- */

static void draw_codepoint(u32 cp) {
    if (cp == '\n') {
        newline();
        return;
    }
    if (cp == '\r') {
        con.col = 0;
        return;
    }
    if (cp == '\t') {
        do draw_codepoint(' '); while (con.col % TAB_WIDTH);
        return;
    }
    if (cp == 0x08) {   /* backspace: one cell to the left, back to the end of the previous line at column 0 */
        if (con.col > 0) {
            con.col--;
        } else if (con.row > 0) {
            con.row--;
            con.col = con.cols - 1;
        }
        return;
    }
    if (cp == 0x1B) {
        con.esc = ESC_START;
        return;
    }
    if (cp < 0x20) return;
    if (con.col >= con.cols) newline();
    if (dry_run()) {
        con.col++;
        return;
    }
    i64 idx = glyph_index(cp);
    const u8 *glyph = font.bitmaps + (u64)(idx < 0 ? font.replacement : (u32)idx) * font.glyph_size;
    u32 fg = con.bold && con.fg_base >= 0 ? palette[con.fg_base + 8] : con.fg, bg = con.bg;
    if (con.reverse) {
        u32 t = fg;
        fg = bg;
        bg = t;
    }
    fb_alpha_mask(MARGIN + con.col * font.cell_w, MARGIN + con.row * font.cell_h, font.cell_w, font.cell_h,
                  glyph, fg, bg);
    con.col++;
}

/* Feeds one byte to the escape sequence parser or the UTF-8 decoder; invalid UTF-8 becomes U+FFFD. */
static void utf8_byte(u8 b) {
    if (con.esc != ESC_NONE && b < 0x80) {
        escape_byte(b);
        return;
    }
    con.esc = ESC_NONE;   /* a sequence cut short by non-ASCII bytes */
    if (con.utf8_need) {
        if ((b & 0xC0) == 0x80) {
            con.utf8_cp = (con.utf8_cp << 6) | (b & 0x3F);
            if (--con.utf8_need == 0) draw_codepoint(con.utf8_cp);
            return;
        }
        con.utf8_need = 0;
        draw_codepoint(0xFFFD);   /* sequence cut short; reprocess this byte below */
    }
    if (b < 0x80) draw_codepoint(b);
    else if ((b & 0xE0) == 0xC0) con.utf8_cp = b & 0x1F, con.utf8_need = 1;
    else if ((b & 0xF0) == 0xE0) con.utf8_cp = b & 0x0F, con.utf8_need = 2;
    else if ((b & 0xF8) == 0xF0) con.utf8_cp = b & 0x07, con.utf8_need = 3;
    else draw_codepoint(0xFFFD);
}

/* Callers hold the console lock (kputs/kprintf take it). */
void console_write(const char *s, size_t n) {
    if (gfx.on && panic_in_progress()) {   /* a panic is read on the screen, whoever has it (no lock: the panic skips it) */
        gfx.on = false;
        fb_shadow_leave();
    }
    if (dry_run()) {
        if (con.screen)
            for (size_t i = 0; i < n; i++) utf8_byte((u8)s[i]);
        return;
    }
    serial_write(s, n);
    if (!con.screen) return;
    cursor_hide();
    for (size_t i = 0; i < n; i++) utf8_byte((u8)s[i]);
    cursor_show();
    last_write_ms = sched_ticks() ? time_ms() : 0;
}

void console_dry_begin(void) {
    dry.saved = con;
    dry.on = true;
}

void console_dry_end(void) {
    if (!dry.on) return;
    dry.on = false;
    con = dry.saved;
}
