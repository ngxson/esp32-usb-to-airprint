// QR codes small enough for the status screen (qr.h): versions 1 to 3, byte
// mode, error correction level L (one Reed-Solomon block). Written from
// ISO/IEC 18004; the mask is the one with the lowest penalty score.
#include "qr.h"

#include <string.h>

#define FN 2        // (while building) a function module: not data, not masked

static const uint8_t DATA_CW[4] = {0, 19, 34, 55};     // data codewords per version at level L
static const uint8_t EC_CW[4] = {0, 7, 10, 15};         // error correction codewords

// GF(256) with x^8 + x^4 + x^3 + x^2 + 1
static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    unsigned r = 0;
    for (int i = 7; i >= 0; i--) {
        r = (r << 1) ^ ((r >> 7) * 0x11d);
        if (b >> i & 1)
            r ^= a;
    }
    return (uint8_t)r;
}

// the remainder of data * x^n by the generator (x - 1)(x - 2)...(x - 2^(n-1))
static void rs_remainder(const uint8_t *data, int len, uint8_t *ec, int n)
{
    uint8_t gen[16] = {0};
    gen[n - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1 < n)
                gen[j] ^= gen[j + 1];
        }
        root = gf_mul(root, 2);
    }
    memset(ec, 0, (size_t)n);
    for (int i = 0; i < len; i++) {
        uint8_t f = data[i] ^ ec[0];
        memmove(ec, ec + 1, (size_t)n - 1);
        ec[n - 1] = 0;
        for (int j = 0; j < n; j++)
            ec[j] ^= gf_mul(gen[j], f);
    }
}

static void fn(uint8_t *m, int size, int x, int y, bool dark)
{
    if (x >= 0 && x < size && y >= 0 && y < size)
        m[y * size + x] = (uint8_t)(FN | dark);
}

// a finder pattern with its separator, centre at cx, cy
static void finder(uint8_t *m, int size, int cx, int cy)
{
    for (int dy = -4; dy <= 4; dy++)
        for (int dx = -4; dx <= 4; dx++) {
            int d = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
            fn(m, size, cx + dx, cy + dy, d != 2 && d != 4);
        }
}

// the 15 format bits (level L, the mask), twice
static void format_info(uint8_t *m, int size, int mask)
{
    unsigned data = 1u << 3 | (unsigned)mask;       // level L is 01
    unsigned rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    unsigned bits = (data << 10 | rem) ^ 0x5412;
#define BIT(i) ((bits >> (i)) & 1)
    for (int i = 0; i <= 5; i++)
        fn(m, size, 8, i, BIT(i));
    fn(m, size, 8, 7, BIT(6));
    fn(m, size, 8, 8, BIT(7));
    fn(m, size, 7, 8, BIT(8));
    for (int i = 9; i < 15; i++)
        fn(m, size, 14 - i, 8, BIT(i));
    for (int i = 0; i < 8; i++)
        fn(m, size, size - 1 - i, 8, BIT(i));
    for (int i = 8; i < 15; i++)
        fn(m, size, 8, size - 15 + i, BIT(i));
#undef BIT
    fn(m, size, 8, size - 8, true);     // always dark
}

static bool mask_bit(int mask, int x, int y)
{
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

// XOR: applying a mask twice removes it
static void apply_mask(uint8_t *m, int size, int mask)
{
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            if (!(m[y * size + x] & FN) && mask_bit(mask, x, y))
                m[y * size + x] ^= 1;
}

// the penalty of one line (a row or a column, step apart): runs of 5 or
// more, and the finder look-alike 1:1:3:1:1 with 4 light modules beside it
static int line_penalty(const uint8_t *p, int step, int size)
{
    int score = 0, run = 0;
    unsigned hist = 0;      // the last 11 modules
    for (int i = 0; i < size; i++) {
        int dark = p[i * step] & 1;
        if (i && dark == (p[(i - 1) * step] & 1)) {
            run++;
            if (run == 5)
                score += 3;
            else if (run > 5)
                score++;
        } else {
            run = 1;
        }
        hist = (hist << 1 | (unsigned)dark) & 0x7ff;
        if (i >= 10 && (hist == 0x5d0 || hist == 0x05d))
            score += 40;
    }
    return score;
}

static int penalty(const uint8_t *m, int size)
{
    int score = 0, dark = 0;
    for (int i = 0; i < size; i++) {
        score += line_penalty(m + i * size, 1, size);
        score += line_penalty(m + i, size, size);
    }
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int c = m[y * size + x] & 1;
            dark += c;
            if (x + 1 < size && y + 1 < size && c == (m[y * size + x + 1] & 1) &&
                c == (m[(y + 1) * size + x] & 1) && c == (m[(y + 1) * size + x + 1] & 1))
                score += 3;     // a 2 x 2 block of one colour
        }
    // every 5 % the dark share is away from 50 %
    int total = size * size;
    int off = dark * 20 - total * 10;
    if (off < 0)
        off = -off;
    score += (off + total - 1) / total > 0 ? ((off + total - 1) / total - 1) * 10 : 0;
    return score;
}

int qr_encode(const char *text, uint8_t *m)
{
    size_t len = strlen(text);
    int version = len <= 17 ? 1 : len <= 32 ? 2 : len <= QR_MAX_TEXT ? 3 : 0;
    if (!version)
        return 0;
    int size = 17 + 4 * version;
    int ndata = DATA_CW[version], nec = EC_CW[version];

    // the codewords: mode 0100, the length, the bytes, 0000, then padding
    uint8_t cw[55 + 15] = {0};
    int nbits = 0;
#define PUT(v, n)                                                      \
    for (int b_ = (n) - 1; b_ >= 0; b_--, nbits++)                     \
        cw[nbits >> 3] |= (uint8_t)((((unsigned)(v) >> b_) & 1) << (7 - (nbits & 7)))
    PUT(4, 4);
    PUT(len, 8);
    for (size_t i = 0; i < len; i++)
        PUT((unsigned char)text[i], 8);
    PUT(0, 4);      // (always fits: the capacities leave 4 bits)
#undef PUT
    for (int i = (nbits + 7) / 8, pad = 0xec; i < ndata; i++, pad ^= 0xec ^ 0x11)
        cw[i] = (uint8_t)pad;
    rs_remainder(cw, ndata, cw + ndata, nec);

    // the function patterns
    memset(m, 0, (size_t)size * (size_t)size);
    finder(m, size, 3, 3);
    finder(m, size, size - 4, 3);
    finder(m, size, 3, size - 4);
    for (int i = 8; i < size - 8; i++) {
        fn(m, size, i, 6, i % 2 == 0);      // timing
        fn(m, size, 6, i, i % 2 == 0);
    }
    if (version >= 2)       // one alignment pattern
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++)
                fn(m, size, size - 7 + dx, size - 7 + dy,
                   ((dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy)) != 1);
    format_info(m, size, 0);    // reserves the modules

    // the data: two columns at a time from the right, up then down, not column 6
    int bit = 0, total = (ndata + nec) * 8;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6)
            right = 5;
        for (int v = 0; v < size; v++)
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                bool up = ((right + 1) & 2) == 0;
                int y = up ? size - 1 - v : v;
                if (m[y * size + x] & FN)
                    continue;
                if (bit < total)
                    m[y * size + x] = cw[bit >> 3] >> (7 - (bit & 7)) & 1;
                bit++;      // (past the codewords: remainder bits, light)
            }
    }

    int best = 0, best_score = -1;
    for (int mask = 0; mask < 8; mask++) {
        apply_mask(m, size, mask);
        format_info(m, size, mask);
        int score = penalty(m, size);
        if (best_score < 0 || score < best_score) {
            best = mask;
            best_score = score;
        }
        apply_mask(m, size, mask);
    }
    apply_mask(m, size, best);
    format_info(m, size, best);
    for (int i = 0; i < size * size; i++)
        m[i] &= 1;
    return size;
}
