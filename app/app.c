/* SPDX-License-Identifier: MPL-2.0 */
/* CANVAS: the FM-1's screen as a pixel art canvas. SELECT moves the cursor across and K1 up (right) and down; the piano keys
 * are 27 colours; PLAY paints, REC erases. Part of fm1-base's unity build, after the platform (gfx.c in scope). */
#include "fastmath.h"

/* ---------------------------------------------------------------- colours --- */
/* one a key, left to right; a cell holds 1 + its key, or 0: bare paper */
static const struct { const char *name; uint8_t r, g, b; } COL[NKEYS] = {
    {"BLACK", 0, 0, 0},            {"CHARCOAL", 50, 50, 58},     {"DARK GREY", 90, 90, 100},
    {"GREY", 140, 140, 150},       {"LIGHT GREY", 200, 200, 208},{"CREAM", 255, 236, 190},
    {"WHITE", 255, 255, 255},      {"RED", 232, 40, 48},         {"DARK RED", 130, 16, 36},
    {"ORANGE", 255, 128, 16},      {"BROWN", 128, 72, 32},       {"YELLOW", 255, 220, 32},
    {"LIME", 160, 224, 40},        {"PEACH", 255, 184, 140},     {"GREEN", 32, 168, 64},
    {"DARK GREEN", 12, 88, 48},    {"TEAL", 0, 150, 150},        {"MINT", 150, 240, 200},
    {"SKY", 90, 196, 255},         {"BLUE", 32, 88, 232},        {"NAVY", 16, 28, 104},
    {"INDIGO", 80, 48, 200},       {"LAVENDER", 196, 168, 255},  {"PURPLE", 150, 50, 210},
    {"MAGENTA", 232, 32, 160},     {"PLUM", 96, 20, 88},         {"PINK", 255, 140, 190},
};
static uint16_t ink[32];                 /* a cell's value -> the panel's bytes; [0] the paper */

/* ---------------------------------------------------------------- picture --- */
static const uint8_t SIZES[] = {16, 24, 40, 60, 120, 240};   /* all divide 240: a cell is a whole number of pixels */
#define NSIZES 6
static uint8_t px[240u * 240u] PLAT_POOL;    /* n x n cells, row by row */
static uint32_t n = 24;                      /* cells a side */
static uint8_t paper;                        /* 0 black, 1 white */
static uint8_t pic_dirty;                    /* changed since it was saved */

#define SET_MAGIC 0x434E5631u                /* "CNV1" */
typedef struct {
    uint32_t magic;
    uint8_t slot, col, brush, grid, size, seen, rsv[2];
} settings_t;
static settings_t set, set_saved;

/* undo: runs of cells, each with the value it had (an undo swaps it with the one there, so the same list redoes) */
#define LOG_N 4096u
#define LOG_FIRST 0x80000000u                /* the first run of a stroke */
static uint32_t lg[LOG_N] PLAT_POOL;         /* x | y << 8 | (len - 1) << 16 | value << 24 | LOG_FIRST */
static uint32_t lg_lo, lg_pos, lg_hi;        /* counts, never wrapped: the oldest, now, the end of what redo has */
static uint8_t stroke_new, stroke_lost;
/* clearing and a new grid size change every cell: the whole picture before is kept instead, and the strokes' list
 * starts again after it. bk: 0 none, 1 undo goes back to it, 2 it was gone back to (bk_px holds what redo brings) */
static uint8_t bk_px[240u * 240u] PLAT_POOL;
static uint32_t bk_n;
static uint8_t bk, bk_size;                  /* bk_size: it was a grid size, turned on from the same picture */

static void log_clear(void) { bk = bk_size = 0; lg_lo = lg_pos = lg_hi = 0; stroke_new = 1; stroke_lost = 0; }

static void stroke(void) { stroke_new = 1; stroke_lost = 0; }

static void log_run(uint32_t y, uint32_t x, uint32_t len, uint32_t old)
{
    if (stroke_lost)
        return;
    lg[lg_pos % LOG_N] = x | y << 8 | (len - 1u) << 16 | old << 24 | (stroke_new ? LOG_FIRST : 0u);
    stroke_new = bk_size = 0;
    if (bk == 2)                             /* drawn on after going back: nothing to redo */
        bk = 0;
    lg_hi = ++lg_pos;
    if (lg_pos - lg_lo >= LOG_N) {           /* full: the oldest stroke goes, whole */
        bk = 0;
        do
            lg_lo++;
        while (lg_lo < lg_pos && !(lg[lg_lo % LOG_N] & LOG_FIRST));
        if (lg_lo == lg_pos)                 /* this one alone is too long to keep */
            stroke_lost = 1;
    }
}

static void log_swap(uint32_t *e)
{
    uint8_t *p = px + (*e >> 8 & 255u) * n + (*e & 255u);
    uint32_t len = (*e >> 16 & 255u) + 1u, v = p[0], i;
    for (i = 0; i < len; i++)
        p[i] = (uint8_t)(*e >> 24 & 31u);
    *e = (*e & ~(31u << 24)) | v << 24;
}

static int undo(void)
{
    if (lg_pos == lg_lo)
        return 0;
    do
        log_swap(&lg[--lg_pos % LOG_N]);
    while (lg_pos > lg_lo && !(lg[lg_pos % LOG_N] & LOG_FIRST));
    stroke();
    return 1;
}

static int redo(void)
{
    if (lg_pos == lg_hi)
        return 0;
    do
        log_swap(&lg[lg_pos++ % LOG_N]);
    while (lg_pos < lg_hi && !(lg[lg_pos % LOG_N] & LOG_FIRST));
    stroke();
    return 1;
}

/* cells x0 .. x1 of row y become v; 1 = any changed */
static int put_run(int32_t y, int32_t x0, int32_t x1, uint32_t v)
{
    uint8_t *row;
    int32_t x, s;
    int any = 0;
    if (y < 0 || y >= (int32_t)n)
        return 0;
    if (x0 < 0)
        x0 = 0;
    if (x1 >= (int32_t)n)
        x1 = (int32_t)n - 1;
    row = px + (uint32_t)y * n;
    for (x = x0; x <= x1;) {
        uint32_t old = row[x];
        for (s = x; x <= x1 && row[x] == old; x++)
            row[x] = (uint8_t)v;
        if (old != v) {
            log_run((uint32_t)y, (uint32_t)s, (uint32_t)(x - s), old);
            any = 1;
        }
    }
    return any;
}

/* flood fill from (x, y). Filled cells are marked 31 first; a region too tangled for the stack is finished by
 * looking again along its edge, so any picture fills whole */
#define FL_N 1024u
static uint16_t fl[FL_N] PLAT_POOL;
static uint32_t fl_n;
static uint8_t fl_over;
static void fl_push(uint32_t x, uint32_t y)
{
    if (fl_n < FL_N)
        fl[fl_n++] = (uint16_t)(x | y << 8);
    else
        fl_over = 1;
}
static void fl_near(uint32_t y, uint32_t x0, uint32_t x1, uint8_t old)   /* each run of old in row y, x0 .. x1 */
{
    const uint8_t *r = px + y * n;
    uint32_t x;
    for (x = x0; x <= x1; x++)
        if (r[x] == old && (x == x0 || r[x - 1] != old))
            fl_push(x, y);
}
static void flood(uint32_t x, uint32_t y, uint8_t v)
{
    uint8_t old = px[y * n + x];
    uint32_t i, s;
    if (old == v)
        return;
    fl_n = 0;
    fl_push(x, y);
    do {
        fl_over = 0;
        while (fl_n) {
            uint32_t at = fl[--fl_n], sy = at >> 8, a = at & 255u, b;
            uint8_t *r = px + sy * n;
            if (r[a] != old)
                continue;
            for (b = a; b + 1u < n && r[b + 1u] == old; b++)
                ;
            while (a && r[a - 1u] == old)
                a--;
            for (i = a; i <= b; i++)
                r[i] = 31;
            if (sy)
                fl_near(sy - 1u, a, b, old);
            if (sy + 1u < n)
                fl_near(sy + 1u, a, b, old);
        }
        if (fl_over)                         /* some were not kept: old cells beside filled ones */
            for (i = 0; i < n * n && fl_n < FL_N; i++) {
                uint32_t cx = i % n;
                if (px[i] == old && ((cx && px[i - 1u] == 31) || (cx + 1u < n && px[i + 1u] == 31) ||
                                     (i >= n && px[i - n] == 31) || (i + n < n * n && px[i + n] == 31)))
                    fl_push(cx, i / n);
            }
    } while (fl_n);
    for (y = 0; y < n; y++)
        for (x = 0; x < n;) {
            uint8_t *r = px + y * n;
            if (r[x] != 31) {
                x++;
                continue;
            }
            for (s = x; x < n && r[x] == 31; x++)
                r[x] = v;
            log_run(y, s, x - s, old);
        }
}

/* ------------------------------------------------- pictures in the flash --- */
/* Seven frames for six pictures: a save goes to a free frame, its head last, and only then is the old copy let go, so
 * a power cut leaves the old one. Cells are packed 8 to 5 bytes */
#define NSLOTS 6u
#define FR_N 7u
#define FR_BASE 0x97000u
#define FR_SIZE 0x9000u
#define FR_DATA 256u
#define FR_MAGIC 0x31505643u                 /* "CVP1" */
_Static_assert(FR_BASE + FR_N * FR_SIZE <= 0xDC000u, "the frames end below the store");
_Static_assert(FR_DATA + 240u * 240u * 5u / 8u <= FR_SIZE, "the largest picture fits a frame");
typedef struct {
    uint32_t magic, seq;
    uint8_t slot, n, paper, rsv;
    uint32_t crc;
} head_t;
static int8_t slot_fr[NSLOTS];               /* each picture's frame, -1 none */
static uint32_t fr_seq, fr_next;

static uint32_t crc_add(uint32_t c, const uint8_t *p, uint32_t len)
{
    static const uint32_t T[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158,
                                   0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4,
                                   0xA00AE278, 0xBDBDF21C};
    while (len--) {
        c ^= *p++;
        c = (c >> 4) ^ T[c & 15u];
        c = (c >> 4) ^ T[c & 15u];
    }
    return c;
}
static uint32_t head_crc(const head_t *h, const uint8_t *data)   /* of the size and paper, then the cells */
{
    return ~crc_add(crc_add(0xFFFFFFFFu, &h->slot, 4), data, (uint32_t)h->n * h->n * 5u / 8u);
}
static const head_t *fr_head(uint32_t f) { return (const head_t *)(const void *)plat_data(FR_BASE + f * FR_SIZE); }

static int size_ok(uint32_t v)
{
    uint32_t i;
    for (i = 0; i < NSIZES; i++)
        if (SIZES[i] == v)
            return 1;
    return 0;
}

static void fr_drop(uint32_t f)              /* let go: its magic's bits cleared, no erase */
{
    static const uint32_t zero = 0;
    uint32_t z = zero;
    plat_data_write(FR_BASE + f * FR_SIZE, &z, 4);
}

static void fr_scan(void)
{
    uint32_t f, s;
    for (s = 0; s < NSLOTS; s++)
        slot_fr[s] = -1;
    for (f = 0; f < FR_N; f++) {
        const head_t *h = fr_head(f);
        if (!h || h->magic != FR_MAGIC || h->slot >= NSLOTS || !size_ok(h->n) || h->paper > 1u ||
            head_crc(h, (const uint8_t *)h + FR_DATA) != h->crc)
            continue;
        if (h->seq >= fr_seq) {
            fr_seq = h->seq + 1u;
            fr_next = (f + 1u) % FR_N;
        }
        s = h->slot;
        if (slot_fr[s] >= 0) {               /* two copies (the power went between): the newer */
            uint32_t o = (uint32_t)slot_fr[s];
            if (fr_head(o)->seq > h->seq) {
                fr_drop(f);
                continue;
            }
            fr_drop(o);
        }
        slot_fr[s] = (int8_t)f;
    }
}

static uint32_t cell_at(const uint8_t *d, uint32_t i)    /* cell i of packed cells */
{
    uint32_t bit = i * 5u, b = bit >> 3, sh = bit & 7u, v = d[b] >> sh;
    if (sh > 3u)
        v |= (uint32_t)d[b + 1u] << (8u - sh);
    return v & 31u;
}

static int pic_save(void)                    /* 0 = saved */
{
    uint32_t f = fr_next, k, s, i, len = n * n * 5u / 8u, base, at = 0;
    uint8_t buf[240];
    head_t h;
    for (k = 0; k < FR_N; k++, f = (f + 1u) % FR_N) {   /* a frame no picture is in */
        for (s = 0; s < NSLOTS && slot_fr[s] != (int8_t)f; s++)
            ;
        if (s == NSLOTS)
            break;
    }
    base = FR_BASE + f * FR_SIZE;
    for (k = 0; k < FR_DATA + len; k += 4096u)
        if (plat_data_erase(base + k))
            return -1;
    for (i = 0; i < n * n;) {
        uint32_t o = 0;
        while (o < sizeof buf && i < n * n) {
            uint32_t lo = 0, hi = 0;         /* eight cells: 20 bits and 20 bits */
            for (k = 0; k < 4u; k++) {
                lo |= (uint32_t)px[i + k] << (5u * k);
                hi |= (uint32_t)px[i + 4u + k] << (5u * k);
            }
            buf[o] = (uint8_t)lo;
            buf[o + 1] = (uint8_t)(lo >> 8);
            buf[o + 2] = (uint8_t)(lo >> 16 | hi << 4);
            buf[o + 3] = (uint8_t)(hi >> 4);
            buf[o + 4] = (uint8_t)(hi >> 12);
            o += 5u;
            i += 8u;
        }
        if (plat_data_write(base + FR_DATA + at, buf, o))
            return -1;
        at += o;
    }
    h.magic = FR_MAGIC;
    h.seq = fr_seq;
    h.slot = set.slot;
    h.n = (uint8_t)n;
    h.paper = paper;
    h.rsv = 0;
    h.crc = head_crc(&h, plat_data(base + FR_DATA));
    for (i = 0; i < n * n; i++)              /* read back before the old copy goes */
        if (cell_at(plat_data(base + FR_DATA), i) != px[i])
            return -1;
    if (plat_data_write(base, &h, sizeof h) || fr_head(f)->magic != FR_MAGIC || fr_head(f)->crc != h.crc)
        return -1;
    if (slot_fr[set.slot] >= 0)
        fr_drop((uint32_t)slot_fr[set.slot]);
    slot_fr[set.slot] = (int8_t)f;
    fr_seq++;
    fr_next = (f + 1u) % FR_N;
    pic_dirty = 0;
    return 0;
}

static void settings_save(void)
{
    if (memcmp(&set, &set_saved, sizeof set) && plat_store_save(OBJ_SETTINGS, &set, sizeof set) == 0)
        set_saved = set;
}

/* ------------------------------------------------------------------ sound --- */
/* a soft pluck as a cell is painted, at the colour's key; MASTER down is silence */
static volatile float ping_inc;
static volatile uint32_t ping_ct;
static float ping_ph, ping_lv, ping_env, gain_now;

static void ping(uint32_t v)
{
    ping_inc = 440.0f * fm_exp2f((float)((int32_t)v - 1 + 53 - 69) / 12.0f) / 44100.0f;
    ping_ct++;
}
void app_render(int32_t *lr, uint32_t cnt, uint32_t master_q12)
{
    static uint32_t seen;
    uint32_t i, pkt;
    float gain = (float)master_q12 / 4096.0f * 1500000.0f, inc = ping_inc;
    while (plat_midi_in(&pkt, 0))            /* MIDI in has nothing to do here: kept empty */
        ;
    if (ping_ct != seen) {
        seen = ping_ct;
        ping_env = 1.0f;
    }
    for (i = 0; i < cnt; i++) {
        float s;
        ping_lv += (ping_env - ping_lv) * 0.02f;
        ping_env *= 0.99975f;
        if (ping_env < 0.0001f)
            ping_env = 0.0f;
        gain_now += (gain - gain_now) * 0.004f;
        ping_ph += inc;
        if (ping_ph >= 1.0f)
            ping_ph -= 1.0f;
        s = (fm_sinf(ping_ph * 6.2831853f) + 0.25f * ping_lv * fm_sinf(ping_ph * 12.5663706f)) * ping_lv * gain_now;
        lr[2 * i] = lr[2 * i + 1] = (int32_t)s;
    }
}
void app_panic(void) { ping_env = ping_lv = 0.0f; }

/* --------------------------------------------------------------------- UI --- */
enum { V_DRAW, V_GALLERY, V_HELP };
static struct {
    uint8_t view, clean, blink, lock, mirror, zoom, msg_top, strips, whole, pen;   /* strips: a bit each 40 rows to draw */
    int8_t msg_sw;                       /* a colour's swatch in the message, -1 none */
    int32_t cx, cy, vx, vy;              /* the cursor; the view's first cell */
    int32_t cpx, vis;                    /* a cell's pixels on the screen; cells across it */
    char msg[2][24];
    uint32_t msg_until, blink_t, moved_t, edit_t, turn_t[2];
    uint32_t keys, btn, rec_t;
    uint8_t sel, newsize;                /* the gallery: the picture picked, a new one's size */
} ui;

static void mark(void) { ui.strips = 63; }
static void mark_px(int32_t y0, int32_t y1)
{
    int32_t s;
    y0 = clamp(y0, 0, 239);
    y1 = clamp(y1, 0, 239);
    for (s = y0 / 40; s <= y1 / 40; s++)
        ui.strips |= (uint8_t)(1u << s);
}

static void cat(char *d, const char *s)
{
    while (*d)
        d++;
    while ((*d++ = *s++))
        ;
}
static void cat_int(char *d, uint32_t v)
{
    char t[12];
    int k = 11;
    t[11] = 0;
    do
        t[--k] = (char)('0' + v % 10u);
    while (v /= 10u);
    cat(d, t + k);
}
static void size_text(char *t, uint32_t v) { t[0] = 0; cat_int(t, v); cat(t, " x "); cat_int(t, v); }

void app_say(const char *a, const char *b)
{
    uint32_t i;
    char t[50];
    for (i = 0; i < 23u && a[i]; i++)
        ui.msg[0][i] = a[i];
    ui.msg[0][i] = 0;
    for (i = 0; i < 23u && b[i]; i++)
        ui.msg[1][i] = b[i];
    ui.msg[1][i] = 0;
    ui.msg_sw = -1;
    ui.msg_until = plat_ms() + 1300u;
    ui.msg_top = (uint8_t)((ui.cy - ui.vy) * ui.cpx >= 120);   /* away from the cursor */
    ui.strips |= 33u;
    ui.whole = 1;
    if (ann_on()) {
        t[0] = 0;
        cat(t, ui.msg[0]);
        cat(t, " ");
        cat(t, ui.msg[1]);
        ann_say(t, 0, ANN_NOW);
    }
}
static void say_int(const char *a, uint32_t v)
{
    char t[12];
    t[0] = 0;
    cat_int(t, v);
    app_say(a, t);
}

static void brush_box(int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1)   /* the cells the brush covers */
{
    int32_t b = set.brush;
    *x0 = ui.cx - (b - 1) / 2;
    *y0 = ui.cy - (b - 1) / 2;
    *x1 = *x0 + b - 1;
    *y1 = *y0 + b - 1;
}
static void mark_cursor(void)
{
    int32_t x0, y0, x1, y1;
    brush_box(&x0, &y0, &x1, &y1);
    mark_px((y0 - ui.vy) * ui.cpx - 8, (y1 + 1 - ui.vy) * ui.cpx + 8);
}

static void view_follow(int centre)          /* the view moved so the cursor is in it, a few cells from its edge */
{
    int32_t m = ui.vis > 16 ? ui.vis / 8 : 1, top = (int32_t)n - ui.vis, x = ui.vx, y = ui.vy;
    if (centre) {
        x = ui.cx - ui.vis / 2;
        y = ui.cy - ui.vis / 2;
    }
    x = clamp(clamp(x, ui.cx + m + 1 - ui.vis, ui.cx - m), 0, top);
    y = clamp(clamp(y, ui.cy + m + 1 - ui.vis, ui.cy - m), 0, top);
    if (x != ui.vx || y != ui.vy)
        mark();
    ui.vx = x;
    ui.vy = y;
}
static void zoom_set(int32_t z)              /* each step doubles a cell, to 30 pixels at most */
{
    int32_t base = 240 / (int32_t)n;
    z = clamp(z, 0, 4);
    while (z && base << z > 30)
        z--;
    ui.zoom = (uint8_t)z;
    ui.cpx = base << z;
    ui.vis = 240 / ui.cpx;
    view_follow(1);
    mark();
}

static void touched(void)
{
    pic_dirty = 1;
    ui.edit_t = plat_ms();
}

static int paint_box(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t v)
{
    int32_t y;
    int any = 0;
    for (y = y0; y <= y1; y++)
        any |= put_run(y, x0, x1, v);
    return any;
}
static void paint(void)                      /* the brush at the cursor, and its mirror images */
{
    uint32_t v = ui.pen == 2 ? 0u : 1u + set.col;
    int32_t x0, y0, x1, y1, e = (int32_t)n - 1;
    int any;
    brush_box(&x0, &y0, &x1, &y1);
    any = paint_box(x0, y0, x1, y1, v);
    if (ui.mirror & 1u)
        any |= paint_box(e - x1, y0, e - x0, y1, v);
    if (ui.mirror & 2u)
        any |= paint_box(x0, e - y1, x1, e - y0, v);
    if (ui.mirror == 3u)
        any |= paint_box(e - x1, e - y1, e - x0, e - y0, v);
    if (!any)
        return;
    touched();
    mark_cursor();
    if (ui.mirror & 2u)
        mark();
    if (v)
        ping(v);
}

static void move(int32_t dx, int32_t dy)
{
    int32_t tx = clamp(ui.cx + dx, 0, (int32_t)n - 1), ty = clamp(ui.cy + dy, 0, (int32_t)n - 1);
    uint32_t now = plat_ms();
    if (ui.lock && now - ui.moved_t > 700u)  /* pen down: a pause starts a new stroke, for undo */
        stroke();
    ui.moved_t = now;
    mark_cursor();
    while (ui.cx != tx || ui.cy != ty) {     /* a cell at a time: a fast turn leaves no gaps (one axis a call) */
        ui.cx += tx > ui.cx ? 1 : tx < ui.cx ? -1 : 0;
        ui.cy += ty > ui.cy ? 1 : ty < ui.cy ? -1 : 0;
        if (ui.pen)
            paint();
    }
    view_follow(0);
    mark_cursor();
    ui.blink = 1;
    ui.blink_t = now;
}

/* a quick turn goes further a click when many cells are in view; a slow one is always a cell */
static int32_t faster(int axis, int32_t e)
{
    uint32_t now = plat_ms(), dt = now - ui.turn_t[axis];
    ui.turn_t[axis] = now;
    if (dt < 35u)
        e *= ui.vis >= 240 ? 6 : ui.vis >= 120 ? 3 : ui.vis >= 60 ? 2 : 1;
    return e;
}

static void inks(void)
{
    uint32_t i;
    ink[0] = swap16(paper ? C_WHITE : C_BLACK);
    for (i = 0; i < NKEYS; i++)
        ink[1u + i] = swap16(RGB(COL[i].r, COL[i].g, COL[i].b));
}

static void pic_open(uint32_t s, uint32_t size)      /* picture s, or a new one of size */
{
    uint32_t i;
    set.slot = (uint8_t)s;
    if (slot_fr[s] >= 0) {
        const head_t *h = fr_head((uint32_t)slot_fr[s]);
        n = h->n;
        paper = h->paper;
        for (i = 0; i < n * n; i++)
            px[i] = (uint8_t)cell_at((const uint8_t *)h + FR_DATA, i);
    } else {
        n = size;
        paper = 0;
        memset(px, 0, sizeof px);
    }
    pic_dirty = 0;
    log_clear();
    inks();
    ui.cx = ui.cy = (int32_t)n / 2;
    ui.lock = ui.pen = 0;
    zoom_set(0);
}

static void backup(void)                     /* the picture as it is, kept for undo */
{
    memcpy(bk_px, px, n * n);
    bk_n = n;
    log_clear();
    bk = 1;
}
static void resized(uint32_t was)            /* n changed: the cursor and the view follow */
{
    static int32_t x0, y0, n0, x1 = -1, y1, n1;      /* where the cursor was last put by hand; where this left it */
    if (x1 != ui.cx || y1 != ui.cy || n1 != (int32_t)was) {
        x0 = ui.cx;
        y0 = ui.cy;
        n0 = (int32_t)was;
    }                                        /* (always from there: turning back and forth never makes it drift) */
    ui.cx = x1 = clamp((2 * x0 + 1) * (int32_t)n / (2 * n0), 0, (int32_t)n - 1);
    ui.cy = y1 = clamp((2 * y0 + 1) * (int32_t)n / (2 * n0), 0, (int32_t)n - 1);
    n1 = (int32_t)n;
    zoom_set(0);
}
static void bk_swap(void)
{
    uint32_t i, m = n > bk_n ? n : bk_n, was = n;
    for (i = 0; i < m * m; i++) {
        uint8_t v = px[i];
        px[i] = bk_px[i];
        bk_px[i] = v;
    }
    n = bk_n;
    bk_n = was;
    bk_size = 0;
    if (n != was)
        resized(was);
}
static int go_back(void)
{
    if (undo())
        return 1;
    if (bk != 1)
        return 0;
    bk_swap();
    bk = 2;
    return 1;
}
static int go_forward(void)
{
    if (bk != 2)
        return redo();
    bk_swap();
    bk = 1;
    return 1;
}

static void clear_all(void)
{
    backup();
    memset(px, 0, n * n);
    touched();
    mark();
    app_say("CLEARED", "OCT- UNDOES");
}

/* the grid a size up or down, the picture scaled to it. Each size is made from the picture as it was before the first
 * turn, so turning back and forth loses nothing until something is drawn */
static void grid_size(int32_t d)
{
    uint32_t i, x, y, was = n;
    char t[16];
    for (i = 0; i + 1u < NSIZES && SIZES[i] != n; i++)
        ;
    i = (uint32_t)clamp((int32_t)i + (d > 0 ? 1 : -1), 0, NSIZES - 1);
    if (SIZES[i] != n) {
        if (!(bk == 1 && bk_size && !lg_hi))
            backup();
        bk_size = 1;
        n = SIZES[i];
        for (y = 0; y < n; y++)              /* each cell: the old one under its middle */
            for (x = 0; x < n; x++)
                px[y * n + x] = bk_px[(2u * y + 1u) * bk_n / (2u * n) * bk_n + (2u * x + 1u) * bk_n / (2u * n)];
        touched();
        resized(was);
    }
    size_text(t, n);
    app_say("GRID", t);
}

static void view_to(uint32_t v)
{
    ui.view = (uint8_t)v;
    ui.msg_until = 0;
    ui.rec_t = 0;
    ui.pen = ui.lock = 0;
    ui.whole = 1;
    mark();
}

static void save_now(int loud)
{
    int bad = pic_dirty || slot_fr[set.slot] < 0 ? pic_save() : 0;
    settings_save();
    ui.edit_t = plat_ms();
    if (bad)
        app_say("SAVE", "FAILED");
    else if (loud)
        say_int("SAVED PICTURE", set.slot + 1u);
}

static void colour(uint32_t c)
{
    set.col = (uint8_t)c;
    app_say(COL[c].name, "");
    ui.msg_sw = (int8_t)c;
    stroke();
    mark_cursor();
    if (ui.pen)
        paint();
    else
        ping(1u + c);
}

static void gallery_button(uint32_t k, uint32_t now)
{
    if (k == B_PLAY || k == B_SEL) {
        pic_open(ui.sel, SIZES[ui.newsize]);
        set.size = ui.newsize;
        view_to(V_DRAW);
        if (slot_fr[ui.sel] < 0) {
            char t[16];
            size_text(t, n);
            app_say("NEW", t);
        } else
            say_int("PICTURE", ui.sel + 1u);
    } else if (k == B_GLO || k == B_HOME) {
        if (slot_fr[set.slot] < 0)           /* it was deleted here: a clean one in its place */
            pic_open(set.slot, n);
        view_to(V_DRAW);
    } else if (k == B_REC && slot_fr[ui.sel] >= 0) {
        ui.rec_t = now ? now : 1u;
        app_say("HOLD REC", "TO DELETE");
    }
}

static void draw_button(uint32_t k)
{
    static const char *const MIR[4] = {"OFF", "LEFT - RIGHT", "UP - DOWN", "BOTH"};
    static uint32_t rec_pos, rec_at;         /* the strokes and the time when REC went down */
    uint32_t v;
    switch (k) {
    case B_REC:
        rec_pos = lg_pos;
        rec_at = plat_ms();
        stroke();
        break;
    case B_PLAY:
        stroke();                            /* (painted by pen_poll) */
        break;
    case B_SEQ:
        ui.lock ^= 1u;
        stroke();
        app_say("PEN", ui.lock ? "DOWN" : "UP");
        break;
    case B_ARP:
        stroke();
        if (px[(uint32_t)ui.cy * n + (uint32_t)ui.cx] != 1u + set.col) {
            flood((uint32_t)ui.cx, (uint32_t)ui.cy, (uint8_t)(1u + set.col));
            touched();
            ping(1u + set.col);
            mark();
        }
        app_say("FILL", stroke_lost ? "TOO BIG TO UNDO" : "");
        stroke();
        break;
    case B_SEL:
        v = px[(uint32_t)ui.cy * n + (uint32_t)ui.cx];
        if (v)
            colour(v - 1u);
        else
            app_say("NO COLOUR", "HERE");
        break;
    case B_OCTDN:
    case B_OCTUP:
        if (k == B_OCTDN ? go_back() : go_forward()) {
            touched();
            app_say(k == B_OCTDN ? "UNDO" : "REDO", "");
        } else
            app_say("NOTHING TO", k == B_OCTDN ? "UNDO" : "REDO");
        mark();
        break;
    case B_LFO:
        ui.mirror = (uint8_t)((ui.mirror + 1u) & 3u);
        app_say("MIRROR", MIR[ui.mirror]);
        mark();
        break;
    case B_ENV:
        set.grid ^= 1u;
        app_say("GRID", set.grid ? "ON" : "OFF");
        mark();
        break;
    case B_FX:
        paper ^= 1u;
        inks();
        touched();
        app_say("PAPER", paper ? "WHITE" : "BLACK");
        mark();
        break;
    case B_HOME:
        if (ui.btn >> B_REC & 1u) {          /* REC held: clear */
            if ((int32_t)(ui.moved_t - rec_at) < 0 && lg_pos > rec_pos)
                undo();                      /* (the cell REC itself rubbed out: undoing the clear brings all back) */
            clear_all();
            break;
        }
        ui.clean ^= 1u;
        ui.msg_until = 0;
        mark();
        break;
    case B_SAVE:
        save_now(1);
        break;
    case B_GLO:
        if (pic_dirty)
            save_now(0);
        if (pic_dirty)                       /* not saved: stay, or opening another would lose it */
            break;
        ui.sel = set.slot;
        view_to(V_GALLERY);
        break;
    case B_EDIT:
        view_to(V_HELP);
        break;
    }
}

static void input(void)
{
    static const uint32_t USED = 1u << B_PLAY | 1u << B_REC | 1u << B_SEQ | 1u << B_ARP | 1u << B_SEL | 1u << B_OCTDN |
                                 1u << B_OCTUP | 1u << B_LFO | 1u << B_ENV | 1u << B_FX | 1u << B_HOME | 1u << B_SAVE |
                                 1u << B_GLO | 1u << B_EDIT;
    uint32_t btn = plat_buttons(), keys = plat_keys(), down = btn & ~ui.btn, kd = keys & ~ui.keys, k, now = plat_ms();
    uint32_t lit = btn;
    int32_t e[NE];
    ui.btn = btn;
    ui.keys = keys;
    for (k = 0; k < NE; k++)
        e[k] = plat_enc((int)k);
    if (ui.view == V_HELP) {
        if (down || kd)
            view_to(V_DRAW);
    } else if (ui.view == V_GALLERY) {
        if (e[EN_SELECT]) {
            ui.sel = (uint8_t)clamp((int32_t)ui.sel + e[EN_SELECT], 0, (int32_t)NSLOTS - 1);
            ui.rec_t = 0;
            ui.whole = 1;
        }
        if (e[EN_K1] && slot_fr[ui.sel] < 0) {
            ui.newsize = (uint8_t)clamp((int32_t)ui.newsize + (e[EN_K1] > 0 ? 1 : -1), 0, NSIZES - 1);
            ui.whole = 1;
        }
        for (k = 0; k < NB && ui.view == V_GALLERY; k++)
            if (down >> k & 1u)
                gallery_button(k, now);
        if (!(btn >> B_REC & 1u))
            ui.rec_t = 0;
        else if (ui.rec_t && now - ui.rec_t > 1500u) {
            ui.rec_t = 0;
            fr_drop((uint32_t)slot_fr[ui.sel]);
            slot_fr[ui.sel] = -1;
            say_int("DELETED PICTURE", ui.sel + 1u);
        }
    } else {
        if (ui.clean && ((down & ~(1u << B_HOME)) || kd || e[EN_SELECT] || e[EN_K1])) {   /* anything else: back to work */
            ui.clean = 0;
            mark();
        }
        for (k = 0; k < NB && ui.view == V_DRAW; k++)
            if (down >> k & 1u)
                draw_button(k);
        if (ui.view == V_DRAW) {
            uint32_t pen = btn >> B_REC & 1u ? 2u : (btn >> B_PLAY & 1u) || ui.lock ? 1u : 0u;
            if (pen != ui.pen) {
                ui.pen = (uint8_t)pen;
                stroke();
                mark_cursor();
                if (pen)
                    paint();
            }
            for (k = 0; k < NKEYS; k++)
                if (kd >> k & 1u)
                    colour(k);
            if (e[EN_K2])
                colour((uint32_t)clamp((int32_t)set.col + e[EN_K2], 0, NKEYS - 1));
            if (e[EN_SELECT])
                move(faster(0, e[EN_SELECT]), 0);
            if (e[EN_K1])                    /* clockwise: up */
                move(0, -faster(1, e[EN_K1]));
            if (e[EN_PRESET])
                grid_size(e[EN_PRESET]);
            if (e[EN_K3]) {
                mark_cursor();
                set.brush = (uint8_t)clamp((int32_t)set.brush + e[EN_K3], 1, 9);
                mark_cursor();
                say_int("BRUSH", set.brush);
            }
            if (e[EN_K4]) {
                zoom_set((int32_t)ui.zoom + (e[EN_K4] > 0 ? 1 : -1));
                say_int("ZOOM x", 1u << ui.zoom);
            }
            if (!set.seen && (e[EN_SELECT] || e[EN_K1] || down))
                set.seen = 1, mark();
        }
    }
    if (ui.view == V_DRAW)
        lit |= (ui.pen == 1 ? LED_PLAY_GREEN : 0u) | (ui.lock ? 1u << B_SEQ : 0u) | (ui.mirror ? 1u << B_LFO : 0u) |
               (pic_dirty ? 1u << B_SAVE : 0u);
    else
        lit |= ui.view == V_GALLERY ? 1u << B_GLO : 1u << B_EDIT;
    plat_lights(lit, 1u << set.col, USED & ~lit, 0x7FFFFFFu & ~(1u << set.col), 1);
}
void app_input_only(void) { input(); }

/* ---------------------------------------------------------------- drawing --- */
static void frame_box(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t c)   /* an outline, a pixel thick */
{
    cv_rect(x0, y0, x1 - x0 + 1, 1, c);
    cv_rect(x0, y1, x1 - x0 + 1, 1, c);
    cv_rect(x0, y0, 1, y1 - y0 + 1, c);
    cv_rect(x1, y0, 1, y1 - y0 + 1, c);
}

static void draw_cursor(int32_t top)
{
    int32_t x0, y0, x1, y1;
    brush_box(&x0, &y0, &x1, &y1);
    x0 = (clamp(x0, 0, (int32_t)n - 1) - ui.vx) * ui.cpx;    /* its pixels on the screen */
    y0 = (clamp(y0, 0, (int32_t)n - 1) - ui.vy) * ui.cpx;
    x1 = (clamp(x1, 0, (int32_t)n - 1) + 1 - ui.vx) * ui.cpx - 1;
    y1 = (clamp(y1, 0, (int32_t)n - 1) + 1 - ui.vy) * ui.cpx - 1;
    if (ui.blink && !ui.pen)                 /* what PLAY would put here */
        cv_rect(x0, y0 - top, x1 - x0 + 1, y1 - y0 + 1, swap16(ink[1u + set.col]));
    if (x1 - x0 < 6) {                       /* too small to find: a wider frame, the cells around left in view */
        x0 -= 2, x1 += 2;
    }
    if (y1 - y0 < 6) {
        y0 -= 2, y1 += 2;
    }
    frame_box(clamp(x0 - 2, 0, 239), clamp(y0 - 2, 0, 239) - top, clamp(x1 + 2, 0, 239), clamp(y1 + 2, 0, 239) - top, C_BLACK);
    frame_box(clamp(x0 - 1, 1, 238), clamp(y0 - 1, 1, 238) - top, clamp(x1 + 1, 1, 238), clamp(y1 + 1, 1, 238) - top, C_WHITE);
}

static void draw_msg(int32_t y)              /* the message bar, its top at canvas row y */
{
    int32_t x = 10;
    cv_rect(0, y, 240, 30, C_BLACK);
    cv_rect(0, ui.msg_top && ui.view == V_DRAW ? y + 29 : y, 240, 1, C_DIM);
    if (ui.msg_sw >= 0) {
        cv_rect(x, y + 6, 26, 18, C_GRAY);
        cv_rect(x + 1, y + 7, 24, 16, swap16(ink[1 + ui.msg_sw]));
        x += 36;
    }
    x = cv_text(x, y + 6, &FONT_B, ui.msg[0], C_WHITE);
    cv_text(x + 8, y + 6, &FONT_B, ui.msg[1], RGB(255, 150, 200));
}

static void draw_strip(uint32_t s)           /* 40 rows of the picture */
{
    int32_t top = (int32_t)s * 40, y, x, c = ui.cpx, cy = top / c, in = top % c;
    uint16_t line = swap16(paper ? RGB(205, 205, 212) : RGB(38, 38, 46));
    int grid = set.grid && !ui.clean && c >= 6;
    cv_begin(240, 40, C_BLACK);
    for (y = 0; y < 40; y++) {
        uint16_t *d = cv_px + y * 240;
        const uint8_t *r = px + (uint32_t)(ui.vy + cy) * n + ui.vx;
        if (y && in)                         /* the same cells as the row above */
            memcpy(d, d - 240, 480);
        else
            for (x = 0; x < ui.vis; x++) {
                uint16_t v = ink[r[x]];
                int32_t k;
                for (k = 0; k < c; k++)
                    *d++ = v;
                if (grid && !r[x])           /* (bare paper only: the picture shows as it is) */
                    d[-1] = line;
            }
        if (++in == c) {
            in = 0;
            cy++;
            if (grid)
                for (d = cv_px + y * 240, x = 0; x < 240; x++)
                    if (!r[x / c])
                        d[x] = line;
        }
    }
    if (!ui.clean) {
        int32_t mid = (int32_t)n / 2;        /* the mirror's line, dashed */
        if (ui.mirror & 1u)
            for (y = 0; y < 40; y += 8)
                cv_rect((mid - ui.vx) * c - 1, y, 1, 4, RGB(255, 90, 170));
        if (ui.mirror & 2u)
            for (x = 0; x < 240; x += 8)
                cv_rect(x, (mid - ui.vy) * c - 1 - top, 4, 1, RGB(255, 90, 170));
        draw_cursor(top);
        if (!set.seen && s == 0) {           /* the very first picture: how to begin */
            cv_text(8, 4, &FONT_XS, "SELECT, K1: MOVE     PLAY: PAINT", C_WHITE);
            cv_text(8, 20, &FONT_XS, "KEYS: COLOURS     EDIT: HELP", RGB(255, 150, 200));
        }
        if (ui.msg_until)
            draw_msg(ui.msg_top ? 0 - top : 210 - top);
    }
    cv_blit(0, (uint32_t)top);
}

static void draw_gallery(void)
{
    uint32_t row, s, x, y;
    char t[24];
    cv_begin(240, 26, C_BLACK);
    cv_text(10, 4, &FONT_B, "PICTURES", C_WHITE);
    cv_blit(0, 0);
    for (row = 0; row < 2u; row++) {         /* three a row: 68 pixels, a frame round the one picked */
        cv_begin(240, 92, C_BLACK);
        for (s = row * 3u; s < row * 3u + 3u; s++) {
            int32_t x0 = 9 + (int32_t)(s % 3u) * 77;
            int on = s == ui.sel;
            cv_rect(x0 - 3, 1, 74, 74, on ? C_WHITE : C_LINE);
            cv_rect(x0 - 1, 3, 70, 70, C_BLACK);
            if (slot_fr[s] >= 0) {
                const head_t *h = fr_head((uint32_t)slot_fr[s]);
                const uint8_t *d = (const uint8_t *)h + FR_DATA;
                for (y = 0; y < 68u; y++)
                    for (x = 0; x < 68u; x++) {
                        uint32_t v = cell_at(d, y * h->n / 68u * h->n + x * h->n / 68u);
                        cv_px[(y + 4u) * 240u + (uint32_t)x0 + x] = v ? ink[v] : swap16(h->paper ? C_WHITE : C_BLACK);
                    }
                t[0] = 0;
                cat_int(t, s + 1u);
            } else {
                cv_text(x0 + 34 - text_w(&FONT_B, "NEW") / 2, on ? 20 : 29, &FONT_B, "NEW", on ? C_WHITE : C_DIM);
                t[0] = 0;
                if (on)
                    size_text(t, SIZES[ui.newsize]);
                cv_text(x0 + 34 - text_w(&FONT_XS, t) / 2, 42, &FONT_XS, t, RGB(255, 150, 200));
                t[0] = 0;
                cat_int(t, s + 1u);
            }
            cv_text(x0 + 34 - text_w(&FONT_XS, t) / 2, 76, &FONT_XS, t, on ? C_WHITE : C_GRAY);
        }
        cv_blit(0, 26u + row * 92u);
    }
    cv_begin(240, 30, C_BLACK);
    if (ui.msg_until)
        draw_msg(0);
    else
        cv_text(10, 8, &FONT_XS, slot_fr[ui.sel] >= 0 ? "PLAY: OPEN     HOLD REC: DELETE" : "PLAY: START     K1: SIZE", C_GRAY);
    cv_blit(0, 210);
}

static void draw_help(void)
{
    static const char *const H[15][2] = {
        {"SELECT / K1", "MOVE"},       {"PLAY", "PAINT (HOLD + TURN)"}, {"REC", "ERASE"},
        {"SEQ", "KEEP PEN DOWN"},      {"KEYS / K2", "COLOUR"},         {"SEL", "PICK COLOUR HERE"},
        {"ARP", "FILL AREA"},          {"K3 / K4", "BRUSH / ZOOM"},     {"OCT- / OCT+", "UNDO / REDO"},
        {"LFO", "MIRROR"},             {"ENV / FX", "GRID LINES / PAPER"},    {"HOME", "JUST THE PICTURE"},
        {"PRESETS", "GRID SIZE"},      {"REC + HOME", "CLEAR ALL"},     {"GLO", "PICTURES"},
    };
    uint32_t i, p;
    for (p = 0; p < 2u; p++) {
        cv_begin(240, 120, C_BLACK);
        for (i = 0; i < 15u; i++) {
            int32_t y = (int32_t)i * 16 - (int32_t)p * 120;
            if (y > -18 && y < 120) {
                cv_text(8, y, &FONT_XS, H[i][0], RGB(255, 150, 200));
                cv_text(98, y, &FONT_XS, H[i][1], C_WHITE);
            }
        }
        cv_blit(0, p * 120u);
    }
}

void app_init(void)
{
    fr_scan();
    if (plat_store_load(OBJ_SETTINGS, &set, sizeof set) != (int)sizeof set || set.magic != SET_MAGIC ||
        set.slot >= NSLOTS || set.col >= NKEYS || !set.brush || set.brush > 9u || set.grid > 1u || set.size >= NSIZES) {
        memset(&set, 0, sizeof set);
        set.magic = SET_MAGIC;
        set.col = 7;                         /* red */
        set.brush = 1;
        set.grid = 1;
        set.size = 1;                        /* 24 x 24 */
    }
    set_saved = set;
}

void app_ui_init(void)
{
    ui.newsize = set.size;
    ui.msg_sw = -1;
    pic_open(set.slot, SIZES[set.size]);
    mark();
}

void app_frame(void)
{
    uint32_t now, s;
    input();
    now = plat_ms();
    if (ann_on() && ann_where())
        ann_say(APP_NAME, 0, ANN_NOW);
    ann_tick(now);
    if (ui.msg_until && (int32_t)(now - ui.msg_until) >= 0) {
        ui.msg_until = 0;
        ui.strips |= 33u;
        ui.whole = 1;
    }
    if (ui.view != V_DRAW) {
        if (ui.whole) {
            ui.whole = 0;
            if (ui.view == V_HELP)
                draw_help();
            else
                draw_gallery();
        }
        return;
    }
    if (pic_dirty && !ui.btn && !ui.pen && now - ui.edit_t > 10000u && now - ui.moved_t > 3000u)
        save_now(0);                         /* hands off for a while: kept */
    if (!ui.clean && now - ui.blink_t >= 400u) {
        ui.blink_t = now;
        ui.blink ^= 1u;
        if (!ui.pen)
            mark_cursor();
    }
    s = ui.strips;                           /* (input may mark more while these are drawn: for the next frame) */
    ui.strips = 0;
    for (now = 0; now < 6u && ui.view == V_DRAW; now++)
        if (s >> now & 1u)
            draw_strip(now);
}

#ifdef PLAT_HOST
int app_expect(const char *what, int *got)
{
    uint32_t i;
    *got = 0;
    if (!strcmp(what, "x")) *got = ui.cx;
    else if (!strcmp(what, "y")) *got = ui.cy;
    else if (!strcmp(what, "n")) *got = (int)n;
    else if (!strcmp(what, "col")) *got = set.col;
    else if (!strcmp(what, "slot")) *got = set.slot;
    else if (!strcmp(what, "dirty")) *got = pic_dirty;
    else if (!strcmp(what, "paper")) *got = paper;
    else if (!strcmp(what, "view")) *got = ui.view;
    else if (!strcmp(what, "cell")) *got = px[(uint32_t)ui.cy * n + (uint32_t)ui.cx];
    else if (!strcmp(what, "painted")) { for (i = 0; i < n * n; i++) *got += px[i] != 0; }
    else if (!strcmp(what, "pictures")) { for (i = 0; i < NSLOTS; i++) *got += slot_fr[i] >= 0; }
    else return 0;
    return 1;
}
#endif
