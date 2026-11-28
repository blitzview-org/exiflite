/* exiflite -- numbers as text, without the C library's locale-dependent
 * formatting (printf and friends follow LC_NUMERIC, ExifTool's output does
 * not). */
#include "internal.h"

#include <string.h>

EXIFLITE_PRIVATE size_t num_u64(char* buf, uint64_t v)
{
    char   tmp[20];
    size_t n = 0, i;
    do {
        tmp[n++] = (char)('0' + (int)(v % 10));
        v /= 10;
    } while (v);
    for (i = 0; i < n; ++i)
        buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
    return n;
}

/* ---------------------------------------------------------------------------
 * Floating point, as Perl (and C) print it: the exact decimal value of the
 * double, rounded half to even -- what glibc's printf does -- from integer
 * arithmetic alone.
 */

#define NUM_WORDS 90        /* 2880 bits: m * 5^1074 and m * 2^971 fit   */
#define NUM_DIGITS 800      /* the exact digits of any double             */

static uint64_t num_bits(double v)
{
    uint64_t b;
    memcpy(&b, &v, sizeof b);
    return b;
}

/* The exact decimal digits of |v| (finite, not 0): "d1 d2 ... dn" with
 * |v| = 0.d1d2...dn * 10^*dexp, no leading or trailing zeros. */
static size_t num_exact(double v, char* digits, int* dexp)
{
    uint32_t w[NUM_WORDS];
    int      nw, e, k, i;
    uint64_t b = num_bits(v);
    int      be = (int)((b >> 52) & 0x7FF);
    uint64_t m = b & (((uint64_t)1 << 52) - 1);
    char     tmp[NUM_DIGITS];
    size_t   n = 0, j;
    int      scale;                           /* decimal places of the integer */

    /* |v| = m * 2^e */
    if (be == 0) {
        e = -1074;                            /* subnormal */
    } else {
        m |= (uint64_t)1 << 52;
        e = be - 1075;
    }
    w[0] = (uint32_t)m;
    w[1] = (uint32_t)(m >> 32);
    nw = 2;
    if (e >= 0) {
        for (k = 0; k < e; ++k) {             /* * 2 */
            uint32_t carry = 0;
            for (i = 0; i < nw; ++i) {
                uint32_t x = w[i];
                w[i] = (x << 1) | carry;
                carry = x >> 31;
            }
            if (carry)
                w[nw++] = carry;
        }
        scale = 0;
    } else {
        for (k = 0; k < -e; ++k) {            /* * 5 */
            uint64_t carry = 0;
            for (i = 0; i < nw; ++i) {
                uint64_t x = (uint64_t)w[i] * 5 + carry;
                w[i] = (uint32_t)x;
                carry = x >> 32;
            }
            if (carry)
                w[nw++] = (uint32_t)carry;
        }
        scale = -e;                           /* value = integer / 10^-e */
    }
    /* the integer in decimal, least significant digit first */
    while (nw > 0) {
        uint64_t rem = 0;
        for (i = nw - 1; i >= 0; --i) {
            uint64_t x = (rem << 32) | w[i];
            w[i] = (uint32_t)(x / 1000000000u);
            rem = x % 1000000000u;
        }
        while (nw > 0 && w[nw - 1] == 0)
            --nw;
        for (k = 0; k < 9 && (nw > 0 || rem); ++k) {
            tmp[n++] = (char)('0' + (int)(rem % 10));
            rem /= 10;
        }
    }
    *dexp = (int)n - scale;
    for (j = 0; j < n; ++j)
        digits[j] = tmp[n - 1 - j];
    while (n > 0 && digits[n - 1] == '0')
        --n;
    return n;
}

/* Rounds digits[0..n) (|v| = 0.digits * 10^*dexp) to its first `keep`
 * digits, half to even; keep may be 0 or negative (a position before the
 * first digit). Returns the new count; a carry out makes "1" with
 * *dexp + 1; a result of zero returns 0. */
static size_t num_round(char* digits, size_t n, int* dexp, int keep)
{
    int    up;
    size_t i;
    if (keep < 0)
        return 0;
    if ((size_t)keep >= n)
        return n;
    if (digits[keep] > '5')
        up = 1;
    else if (digits[keep] < '5')
        up = 0;
    else {
        up = 0;
        for (i = (size_t)keep + 1; i < n; ++i)
            if (digits[i] != '0')
                up = 1;
        if (!up)                            /* a tie: to even */
            up = keep > 0 && (digits[keep - 1] - '0') % 2 == 1;
    }
    n = (size_t)keep;
    if (up) {
        i = n;
        while (i > 0 && digits[i - 1] == '9')
            --i;
        if (i == 0) {
            digits[0] = '1';
            ++*dexp;
            return 1;
        }
        digits[i - 1]++;
        n = i;
    }
    while (n > 0 && digits[n - 1] == '0')
        --n;
    return n;
}

/* printf("%.<prec>f", v) */
EXIFLITE_PRIVATE size_t num_fmt_f(char* buf, double v, int prec)
{
    char   digits[NUM_DIGITS];
    int    dexp = 0, pos;
    size_t n = 0, o = 0;
    if (num_bits(v) >> 63)
        buf[o++] = '-';
    if (v != 0) {
        n = num_exact(v, digits, &dexp);
        n = num_round(digits, n, &dexp, dexp + prec);
    }
    if (n == 0)
        dexp = 1;
    /* integer part: digits at positions 0 .. dexp-1 */
    if (dexp <= 0)
        buf[o++] = '0';
    for (pos = 0; pos < dexp; ++pos)
        buf[o++] = (size_t)pos < n ? digits[pos] : '0';
    if (prec > 0) {
        buf[o++] = '.';
        for (pos = dexp; pos < dexp + prec; ++pos)
            buf[o++] = (pos >= 0 && (size_t)pos < n) ? digits[pos] : '0';
    }
    buf[o] = 0;
    return o;
}

/* printf("%.<prec>g", v); Perl prints a number as "%.15g" */
EXIFLITE_PRIVATE size_t num_fmt_g(char* buf, double v, int prec)
{
    char   digits[NUM_DIGITS];
    int    dexp = 1, x, pos;
    size_t n = 0, o = 0;
    if (prec == 0)
        prec = 1;
    if (num_bits(v) >> 63)
        buf[o++] = '-';
    if (v == 0) {
        buf[o++] = '0';
        buf[o] = 0;
        return o;
    }
    n = num_exact(v, digits, &dexp);
    n = num_round(digits, n, &dexp, prec);
    x = dexp - 1;                           /* the exponent of %e */
    if (x < -4 || x >= prec) {
        buf[o++] = digits[0];
        if (n > 1) {
            buf[o++] = '.';
            for (pos = 1; (size_t)pos < n; ++pos)
                buf[o++] = digits[pos];
        }
        buf[o++] = 'e';
        buf[o++] = x < 0 ? '-' : '+';
        if (x < 0)
            x = -x;
        if (x >= 100)
            buf[o++] = (char)('0' + x / 100);
        buf[o++] = (char)('0' + x / 10 % 10);
        buf[o++] = (char)('0' + x % 10);
    } else {
        if (dexp <= 0)
            buf[o++] = '0';
        for (pos = 0; pos < dexp; ++pos)
            buf[o++] = (size_t)pos < n ? digits[pos] : '0';
        if ((int)n > dexp) {
            buf[o++] = '.';
            for (pos = dexp; pos < (int)n; ++pos)
                buf[o++] = pos < 0 ? '0' : digits[pos];
        }
    }
    buf[o] = 0;
    return o;
}

/* A decimal number as Perl reads one: [+-]digits[.digits][(e|E)[+-]digits].
 * Only where the conversion is exact in one IEEE operation (at most 19
 * significant digits making an integer below 2^53, a power of ten up to
 * 10^22) -- enough for "%.10g" texts; returns 0 otherwise. */
EXIFLITE_PRIVATE int num_parse(const char* s, size_t len, double* out)
{
    static const double pow10[23] = {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
        1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
    };
    size_t   i = 0;
    int      neg = 0, k = 0, any = 0, nd = 0, ex = 0, eneg = 0;
    uint64_t m = 0;
    double   v;

    if (i < len && (s[i] == '+' || s[i] == '-'))
        neg = s[i++] == '-';
    for (; i < len && s[i] >= '0' && s[i] <= '9'; ++i, any = 1) {
        if (m || s[i] != '0') {
            if (++nd > 19)
                return 0;
            m = m * 10 + (uint64_t)(s[i] - '0');
        }
    }
    if (i < len && s[i] == '.') {
        for (++i; i < len && s[i] >= '0' && s[i] <= '9'; ++i, any = 1) {
            if (m || s[i] != '0') {
                if (++nd > 19)
                    return 0;
                m = m * 10 + (uint64_t)(s[i] - '0');
            }
            --k;
        }
    }
    if (!any)
        return 0;
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        int d = 0;
        ++i;
        if (i < len && (s[i] == '+' || s[i] == '-'))
            eneg = s[i++] == '-';
        for (; i < len && s[i] >= '0' && s[i] <= '9' && ex < 1000; ++i, d = 1)
            ex = ex * 10 + (s[i] - '0');
        if (!d)
            return 0;
        k += eneg ? -ex : ex;
    }
    if (i != len || m >= ((uint64_t)1 << 53))
        return 0;
    if (m == 0)
        k = 0;
    if (k < -22 || k > 22)
        return 0;
    v = k < 0 ? (double)m / pow10[-k] : (double)m * pow10[k];
    *out = neg ? -v : v;
    return 1;
}
