/* SPDX-License-Identifier: MPL-2.0 */
/* CANVAS: the FM-1's screen as a pixel art canvas. SELECT moves the cursor across and K1 up (right) and down; the piano keys
 * are 27 colours; PLAY paints, REC erases. Part of fm1-base's unity build, after the platform (gfx.c in scope). */
#include "fastmath.h"

/* ---------------------------------------------------------------- colours --- */
/* one a key, left to right, each in nine shades: four towards black, itself, four towards white. A cell holds its tone
 * (tone_of), or 0: bare paper */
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
#define SHADES 9u
#define SHADE_MAX 4
#define TONES (NKEYS * SHADES)               /* 243: 1 .. TONES, and 255 is free for the fill to mark with */
_Static_assert(TONES < 255u, "a tone is a byte");
static uint32_t tone_of(uint32_t key, int32_t shade) { return 1u + key * SHADES + (uint32_t)(shade + SHADE_MAX); }
static uint16_t ink[256];                /* a cell's value -> the panel's bytes; [0] the paper */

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
    uint8_t slot, col, brush, grid, size, seen;
    int8_t shade;                            /* -4 darker .. 0 the colour itself .. 4 lighter */
    uint8_t rsv;
} settings_t;
static settings_t set, set_saved;

/* undo: runs of cells, each with the value it had (an undo swaps it with the one there, so the same list redoes) */
#define LOG_N 4096u
static uint32_t lg[LOG_N] PLAT_POOL;         /* x | y << 8 | (len - 1) << 16 | value << 24 */
static uint8_t lg_first[LOG_N] PLAT_POOL;    /* 1 = the first run of a stroke */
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
    lg[lg_pos % LOG_N] = x | y << 8 | (len - 1u) << 16 | old << 24;
    lg_first[lg_pos % LOG_N] = stroke_new;
    stroke_new = bk_size = 0;
    if (bk == 2)                             /* drawn on after going back: nothing to redo */
        bk = 0;
    lg_hi = ++lg_pos;
    if (lg_pos - lg_lo >= LOG_N) {           /* full: the oldest stroke goes, whole */
        bk = 0;
        do
            lg_lo++;
        while (lg_lo < lg_pos && !lg_first[lg_lo % LOG_N]);
        if (lg_lo == lg_pos)                 /* this one alone is too long to keep */
            stroke_lost = 1;
    }
}

static void log_swap(uint32_t *e)
{
    uint8_t *p = px + (*e >> 8 & 255u) * n + (*e & 255u);
    uint32_t len = (*e >> 16 & 255u) + 1u, v = p[0], i;
    for (i = 0; i < len; i++)
        p[i] = (uint8_t)(*e >> 24);
    *e = (*e & 0xFFFFFFu) | v << 24;
}

static int undo(void)
{
    if (lg_pos == lg_lo)
        return 0;
    do
        log_swap(&lg[--lg_pos % LOG_N]);
    while (lg_pos > lg_lo && !lg_first[lg_pos % LOG_N]);
    stroke();
    return 1;
}

static int redo(void)
{
    if (lg_pos == lg_hi)
        return 0;
    do
        log_swap(&lg[lg_pos++ % LOG_N]);
    while (lg_pos < lg_hi && !lg_first[lg_pos % LOG_N]);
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

/* flood fill from (x, y). Filled cells are marked 255 first; a region too tangled for the stack is finished by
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
                r[i] = 255;
            if (sy)
                fl_near(sy - 1u, a, b, old);
            if (sy + 1u < n)
                fl_near(sy + 1u, a, b, old);
        }
        if (fl_over)                         /* some were not kept: old cells beside filled ones */
            for (i = 0; i < n * n && fl_n < FL_N; i++) {
                uint32_t cx = i % n;
                if (px[i] == old && ((cx && px[i - 1u] == 255) || (cx + 1u < n && px[i + 1u] == 255) ||
                                     (i >= n && px[i - n] == 255) || (i + n < n * n && px[i + n] == 255)))
                    fl_push(cx, i / n);
            }
    } while (fl_n);
    for (y = 0; y < n; y++)
        for (x = 0; x < n;) {
            uint8_t *r = px + y * n;
            if (r[x] != 255) {
                x++;
                continue;
            }
            for (s = x; x < n && r[x] == 255; x++)
                r[x] = v;
            log_run(y, s, x - s, old);
        }
}

/* ------------------------------------------------- pictures in the flash --- */
/* A picture takes the 4 KB sectors it needs, wherever they are free: a head and the list of its tones in the first, then
 * its cells, each as few bits as that list needs. A save goes to free sectors, its head last, and only then is the old
 * copy let go, so a power cut leaves the old one. (Pictures of the first version, CVP1, are read as they are) */
#define NSLOTS 6u
#define FL_BASE 0x97000u
#define FL_NSEC 69u
#define PIC_TONES 256u                       /* in the first sector: the tones, then the cells */
#define PIC_CELLS 512u
#define PIC_MAXSEC 15u
#define PIC_MAGIC 0x32505643u                /* "CVP2" */
#define OLD_MAGIC 0x31505643u                /* "CVP1": seven frames of nine sectors, 5 bits a cell */
_Static_assert(FL_BASE + FL_NSEC * 4096u <= 0xDC000u, "the pictures end below the store");
_Static_assert(PIC_CELLS + 240u * 240u <= PIC_MAXSEC * 4096u, "the largest picture, 8 bits a cell, has its sectors");
typedef struct {
    uint32_t magic, seq, crc;
    uint8_t slot, n, paper, bits, tones, rsv[3];   /* tones: how many, less one */
    uint8_t sec[16];
} head_t;
typedef struct {
    uint32_t magic, seq;
    uint8_t slot, n, paper, rsv;
    uint32_t crc;
} old_head_t;
typedef struct {                             /* a picture found: n 0 = none */
    uint32_t seq, cells;                     /* cells: where they begin, from the start of its first sector */
    uint8_t n, paper, bits, nsec, old, sec[16], tone[256];
} pic_t;
static pic_t pics[NSLOTS];
static uint32_t pic_seq = 1, sec_next;

static const uint8_t *sec_ptr(uint32_t s) { return (const uint8_t *)plat_data(FL_BASE + s * 4096u); }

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

static uint32_t cell_bytes(uint32_t side, uint32_t bits) { return side * side * bits / 8u; }   /* (side * side: in eights) */

static uint32_t pic_crc(const pic_t *p, const head_t *h)     /* of the head's fields, the tones and the cells */
{
    uint32_t c = crc_add(0xFFFFFFFFu, &h->slot, 24), at = PIC_CELLS, left = cell_bytes(p->n, p->bits);
    c = crc_add(c, p->tone, h->tones + 1u);
    while (left) {
        uint32_t k = 4096u - (at & 4095u);
        if (k > left)
            k = left;
        c = crc_add(c, sec_ptr(p->sec[at >> 12]) + (at & 4095u), k);
        at += k;
        left -= k;
    }
    return ~c;
}

static uint32_t pic_cell(const pic_t *p, uint32_t i)         /* cell i of a saved picture */
{
    uint32_t bit = i * p->bits, at = p->cells + (bit >> 3), sh = bit & 7u;
    uint32_t v = (uint32_t)sec_ptr(p->sec[at >> 12])[at & 4095u] >> sh;
    if (sh + p->bits > 8u) {
        at++;
        v |= (uint32_t)sec_ptr(p->sec[at >> 12])[at & 4095u] << (8u - sh);
    }
    return p->tone[v & ((1u << p->bits) - 1u)];
}

static int size_ok(uint32_t v)
{
    uint32_t i;
    for (i = 0; i < NSIZES; i++)
        if (SIZES[i] == v)
            return 1;
    return 0;
}

static void head_drop(uint32_t sec)          /* let go: its magic's bits cleared, no erase */
{
    uint32_t z = 0;
    plat_data_write(FL_BASE + sec * 4096u, &z, 4);
}
static void pic_drop(uint32_t slot)
{
    if (pics[slot].n)
        head_drop(pics[slot].sec[0]);
    pics[slot].n = 0;
}

static int pic_read(uint32_t s, pic_t *p, uint32_t *slot)    /* the picture whose head is in sector s; 0 = none */
{
    uint32_t i;
    const head_t *h = (const head_t *)(const void *)sec_ptr(s);
    memset(p, 0, sizeof *p);
    if (h->magic == PIC_MAGIC) {
        if (h->slot >= NSLOTS || !size_ok(h->n) || h->paper > 1u || !h->bits || h->bits > 8u || h->sec[0] != s)
            return 0;
        p->n = h->n;
        p->bits = h->bits;
        p->cells = PIC_CELLS;
        p->nsec = (uint8_t)((PIC_CELLS + cell_bytes(p->n, p->bits) + 4095u) / 4096u);
        for (i = 0; i < p->nsec; i++) {
            if (h->sec[i] >= FL_NSEC)
                return 0;
            p->sec[i] = h->sec[i];
        }
        for (i = 0; i <= h->tones; i++)
            p->tone[i] = sec_ptr(s)[PIC_TONES + i];
        if (pic_crc(p, h) != h->crc)
            return 0;
        for (i = 0; i <= h->tones; i++)
            if (p->tone[i] > TONES)
                return 0;
        p->seq = h->seq;
        p->paper = h->paper;
        *slot = h->slot;
        return 1;
    }
    if (h->magic == OLD_MAGIC && s % 9u == 0 && s < 63u) {
        const old_head_t *o = (const old_head_t *)(const void *)h;
        if (o->slot >= NSLOTS || !size_ok(o->n) || o->paper > 1u ||
            ~crc_add(crc_add(0xFFFFFFFFu, &o->slot, 4), sec_ptr(s) + 256, cell_bytes(o->n, 5)) != o->crc)
            return 0;
        p->old = 1;
        p->n = o->n;
        p->bits = 5;
        p->cells = 256;
        p->nsec = (uint8_t)((256u + cell_bytes(p->n, 5) + 4095u) / 4096u);
        for (i = 0; i < p->nsec; i++)
            p->sec[i] = (uint8_t)(s + i);
        for (i = 1; i <= NKEYS; i++)
            p->tone[i] = (uint8_t)tone_of(i - 1u, 0);
        p->seq = o->seq;
        p->paper = o->paper;
        *slot = o->slot;
        return 1;
    }
    return 0;
}

static void pic_scan(void)
{
    static pic_t p PLAT_POOL;
    uint32_t s, k;
    for (k = 0; k < NSLOTS; k++)
        pics[k].n = 0;
    for (s = 0; s < FL_NSEC; s++) {
        if (!pic_read(s, &p, &k))
            continue;
        if (p.seq >= pic_seq) {
            pic_seq = p.seq + 1u;
            sec_next = (p.sec[p.nsec - 1u] + 1u) % FL_NSEC;
        }
        if (pics[k].n) {                     /* two copies (the power went between): the newer */
            if (pics[k].seq > p.seq) {
                head_drop(s);
                continue;
            }
            head_drop(pics[k].sec[0]);
        }
        pics[k] = p;
    }
}

static int pic_save(void)                    /* 0 = saved, 1 = no room, -1 = the flash failed */
{
    static pic_t p PLAT_POOL;
    static uint8_t used[FL_NSEC], code[256];
    uint8_t buf[256];
    head_t h;
    uint32_t i, k, s, cnt = 0, at, acc = 0, nacc = 0, o = 0;
    memset(&p, 0, sizeof p);
    memset(&h, 0, sizeof h);
    memset(used, 0, sizeof used);
    memset(code, 0, sizeof code);
    for (i = 0; i < n * n; i++)              /* the tones in it, each with its number */
        code[px[i]] = 1;
    for (i = 0; i < 256u; i++)
        if (code[i]) {
            code[i] = (uint8_t)cnt;
            p.tone[cnt++] = (uint8_t)i;
        }
    for (p.bits = 1; 1u << p.bits < cnt; p.bits++)
        ;
    p.n = (uint8_t)n;
    p.paper = paper;
    p.seq = pic_seq;
    p.cells = PIC_CELLS;
    p.nsec = (uint8_t)((PIC_CELLS + cell_bytes(n, p.bits) + 4095u) / 4096u);
    for (k = 0; k < NSLOTS; k++)
        for (i = 0; pics[k].n && i < pics[k].nsec; i++)
            used[pics[k].sec[i]] = 1;
    for (i = 0, s = sec_next, k = 0; i < FL_NSEC && k < p.nsec; i++, s = (s + 1u) % FL_NSEC)
        if (!used[s])
            p.sec[k++] = (uint8_t)s;
    if (k < p.nsec)
        return 1;
    for (i = 0; i < p.nsec; i++)
        if (plat_data_erase(FL_BASE + p.sec[i] * 4096u))
            return -1;
    if (plat_data_write(FL_BASE + p.sec[0] * 4096u + PIC_TONES, p.tone, 256))
        return -1;
    for (i = 0, at = PIC_CELLS; i < n * n; i++) {
        acc |= (uint32_t)code[px[i]] << nacc;
        nacc += p.bits;
        while (nacc >= 8u) {
            buf[o++] = (uint8_t)acc;
            acc >>= 8;
            nacc -= 8u;
        }
        if (o == sizeof buf || (i + 1u == n * n && o)) {     /* (a page at a time: never over a sector's end) */
            if (plat_data_write(FL_BASE + p.sec[at >> 12] * 4096u + (at & 4095u), buf, o))
                return -1;
            at += o;
            o = 0;
        }
    }
    for (i = 0; i < n * n; i++)              /* read back before the old copy goes */
        if (pic_cell(&p, i) != px[i])
            return -1;
    h.magic = PIC_MAGIC;
    h.seq = p.seq;
    h.slot = set.slot;
    h.n = p.n;
    h.paper = p.paper;
    h.bits = p.bits;
    h.tones = (uint8_t)(cnt - 1u);
    for (i = 0; i < p.nsec; i++)
        h.sec[i] = p.sec[i];
    h.crc = pic_crc(&p, &h);
    if (plat_data_write(FL_BASE + p.sec[0] * 4096u, &h, sizeof h) || memcmp(sec_ptr(p.sec[0]), &h, sizeof h))
        return -1;
    pic_drop(set.slot);
    pics[set.slot] = p;
    pic_seq++;
    sec_next = (p.sec[p.nsec - 1u] + 1u) % FL_NSEC;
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

static void ping(uint32_t v)                 /* a tone, by its key */
{
    v = 1u + (v - 1u) / SHADES;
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
    uint32_t keys, btn, rec_t, spent;    /* spent: buttons held since another view: they don't paint here */
    uint8_t sel, newsize;                /* the gallery: the picture picked, a new one's size */
} ui;

static uint32_t tone_now(void) { return tone_of(set.col, set.shade); }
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
    uint32_t v = ui.pen == 2 ? 0u : tone_now();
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
    for (i = 0; i < TONES; i++) {
        static const uint8_t MIX[SHADES] = {166, 123, 82, 41, 0, 46, 92, 138, 184};   /* of 256: black, then white */
        uint32_t k = i / SHADES, sh = i % SHADES, m = MIX[sh], w = sh > SHADE_MAX ? 255u * m : 0u, l = 256u - m;
        uint32_t cr = (COL[k].r * l + w) >> 8, cg = (COL[k].g * l + w) >> 8, cb = (COL[k].b * l + w) >> 8;
        ink[1u + i] = swap16(RGB(cr, cg, cb));
    }
}

static void pic_open(uint32_t s, uint32_t size)      /* picture s, or a new one of size */
{
    uint32_t i;
    set.slot = (uint8_t)s;
    if (pics[s].n) {
        n = pics[s].n;
        paper = pics[s].paper;
        for (i = 0; i < n * n; i++)
            px[i] = (uint8_t)pic_cell(&pics[s], i);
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
    ui.spent = ui.btn;
    ui.whole = 1;
    mark();
}

static void save_now(int loud)
{
    int bad = pic_dirty || !pics[set.slot].n ? pic_save() : 0;
    settings_save();
    ui.edit_t = plat_ms();
    if (bad)
        app_say(bad > 0 ? "NO ROOM" : "SAVE", bad > 0 ? "DELETE ONE IN GLO" : "FAILED");
    else if (loud)
        say_int("SAVED PICTURE", set.slot + 1u);
}

static void colour(uint32_t c, int32_t shade)
{
    char t[16];
    set.col = (uint8_t)c;
    set.shade = (int8_t)shade;
    t[0] = 0;
    if (shade) {
        cat(t, shade > 0 ? "LIGHT " : "DARK ");
        cat_int(t, (uint32_t)(shade > 0 ? shade : -shade));
    }
    app_say(COL[c].name, t);
    ui.msg_sw = (int8_t)c;
    stroke();
    mark_cursor();
    if (ui.pen)
        paint();
    else
        ping(tone_now());
}

static void gallery_button(uint32_t k, uint32_t now)
{
    if ((k == B_GLO || k == B_HOME || k == B_PLAY || k == B_SEL) && pic_dirty) {   /* not saved: it is kept as it is */
        if (ui.sel == set.slot || k == B_GLO || k == B_HOME)
            view_to(V_DRAW);
        else
            app_say("NO ROOM", "DELETE ONE");
    } else if (k == B_PLAY || k == B_SEL) {
        pic_open(ui.sel, SIZES[ui.newsize]);
        set.size = ui.newsize;
        view_to(V_DRAW);
        if (!pics[ui.sel].n) {
            char t[16];
            size_text(t, n);
            app_say("NEW", t);
        } else
            say_int("PICTURE", ui.sel + 1u);
    } else if (k == B_GLO || k == B_HOME) {
        if (!pics[set.slot].n)           /* it was deleted here: a clean one in its place */
            pic_open(set.slot, n);
        view_to(V_DRAW);
    } else if (k == B_REC && pics[ui.sel].n) {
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
        if (px[(uint32_t)ui.cy * n + (uint32_t)ui.cx] != tone_now()) {
            flood((uint32_t)ui.cx, (uint32_t)ui.cy, (uint8_t)tone_now());
            touched();
            ping(tone_now());
            mark();
        }
        app_say("FILL", stroke_lost ? "TOO BIG TO UNDO" : "");
        stroke();
        break;
    case B_SEL:
        v = px[(uint32_t)ui.cy * n + (uint32_t)ui.cx];
        if (v)
            colour((v - 1u) / SHADES, (int32_t)((v - 1u) % SHADES) - SHADE_MAX);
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
    ui.spent &= btn;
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
        if (e[EN_K1] && !pics[ui.sel].n) {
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
            pic_drop(ui.sel);
            if (ui.sel == set.slot)
                pic_dirty = 0;
            else if (pic_dirty)              /* there may be room now */
                save_now(0);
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
            uint32_t held = btn & ~ui.spent, pen = held >> B_REC & 1u ? 2u : (held >> B_PLAY & 1u) || ui.lock ? 1u : 0u;
            if (pen != ui.pen) {
                ui.pen = (uint8_t)pen;
                stroke();
                mark_cursor();
                if (pen)
                    paint();
            }
            for (k = 0; k < NKEYS; k++)
                if (kd >> k & 1u)
                    colour(k, 0);
            if (e[EN_K2])
                colour((uint32_t)clamp((int32_t)set.col + e[EN_K2], 0, NKEYS - 1), 0);
            if (e[EN_ALGO])                  /* more white, or more black, in the same colour */
                colour(set.col, clamp(set.shade + (e[EN_ALGO] > 0 ? 1 : -1), -SHADE_MAX, SHADE_MAX));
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
        cv_rect(x0, y0 - top, x1 - x0 + 1, y1 - y0 + 1, swap16(ink[tone_now()]));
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
        int32_t k;                           /* its nine shades, the one picked taller and framed */
        for (k = -SHADE_MAX; k <= SHADE_MAX; k++, x += 9) {
            int on = k == set.shade;
            if (on)
                cv_rect(x - 1, y + 3, 11, 24, C_WHITE);
            cv_rect(x, y + (on ? 4 : 9), 9, on ? 22 : 12, swap16(ink[tone_of((uint32_t)ui.msg_sw, k)]));
            if (on)
                cv_rect(x + 9, y + 3, 1, 24, C_WHITE);
        }
        x += 8;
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
            if (pics[s].n) {
                const pic_t *h = &pics[s];
                for (y = 0; y < 68u; y++)
                    for (x = 0; x < 68u; x++) {
                        uint32_t v = pic_cell(h, y * h->n / 68u * h->n + x * h->n / 68u);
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
        cv_text(10, 8, &FONT_XS, pics[ui.sel].n ? "PLAY: OPEN     HOLD REC: DELETE" : "PLAY: START     K1: SIZE", C_GRAY);
    cv_blit(0, 210);
}

static void draw_help(void)
{
    static const char *const H[15][2] = {
        {"SELECT / K1", "MOVE"},       {"PLAY / REC", "PAINT / ERASE (HOLD)"}, {"ALGORITHM", "LIGHTER / DARKER"},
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
    pic_scan();
    if (plat_store_load(OBJ_SETTINGS, &set, sizeof set) != (int)sizeof set || set.magic != SET_MAGIC ||
        set.slot >= NSLOTS || set.col >= NKEYS || !set.brush || set.brush > 9u || set.grid > 1u || set.shade < -SHADE_MAX || set.shade > SHADE_MAX || set.size >= NSIZES) {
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
    else if (!strcmp(what, "pictures")) { for (i = 0; i < NSLOTS; i++) *got += pics[i].n != 0; }
    else if (!strcmp(what, "shade")) *got = set.shade;
    else if (!strcmp(what, "slotn")) *got = pics[set.slot].n;
    else if (!strcmp(what, "tones")) {       /* every tone there is, and noise: the most a picture can take */
        for (i = 0; i < n * n; i++)
            px[i] = (uint8_t)(i * 2654435761u >> 16) % (TONES + 1u);
        touched();
        mark();
    } else if (!strcmp(what, "first")) {     /* a picture of the first version, in slot 6 */
        uint8_t d[256 + 160];
        old_head_t h = {OLD_MAGIC, 9, 5, 16, 1, 0, 0};
        memset(d, 0xFF, sizeof d);
        for (i = 0; i < 160u; i += 5u)       /* eight cells of 8: red */
            d[256 + i] = 0x08, d[257 + i] = 0x21, d[258 + i] = 0x84, d[259 + i] = 0x10, d[260 + i] = 0x42;
        h.crc = ~crc_add(crc_add(0xFFFFFFFFu, &h.slot, 4), d + 256, 160);
        memcpy(d, &h, sizeof h);
        plat_data_erase(FL_BASE + 54u * 4096u);
        plat_data_write(FL_BASE + 54u * 4096u, d, sizeof d);
    } else return 0;
    return 1;
}
#endif
