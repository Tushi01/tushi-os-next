/* Ed25519 verification (RFC 8032). See ed25519.h for scope and
 * strictness rules. Field: GF(p), p = 2^255-19, radix 2^51. */
#include "ed25519.h"
#include "sha512.h"

typedef struct { uint64_t v[5]; } fe;
typedef struct { fe x, y, z, t; } point;

#define MASK51 ((1ULL << 51) - 1)

/* d = -121665/121666 mod p, 2d, I = sqrt(-1), base point B. */
static const fe FE_D = {{0x34dca135978a3ULL, 0x1a8283b156ebdULL,
                         0x5e7a26001c029ULL, 0x739c663a03cbbULL,
                         0x52036cee2b6ffULL}};
static const fe FE_D2 = {{0x69b9426b2f159ULL, 0x35050762add7aULL,
                          0x3cf44c0038052ULL, 0x6738cc7407977ULL,
                          0x2406d9dc56dffULL}};
static const fe FE_I = {{0x61b274a0ea0b0ULL, 0xd5a5fc8f189dULL,
                         0x7ef5e9cbd0c60ULL, 0x78595a6804c9eULL,
                         0x2b8324804fc1dULL}};
static const fe FE_BX = {{0x62d608f25d51aULL, 0x412a4b4f6592aULL,
                          0x75b7171a4b31dULL, 0x1ff60527118feULL,
                          0x216936d3cd6e5ULL}};
static const fe FE_BY = {{0x6666666666658ULL, 0x4ccccccccccccULL,
                          0x1999999999999ULL, 0x3333333333333ULL,
                          0x6666666666666ULL}};

/* L = 2^252 + 27742317777372353535851937790883648493, little-endian. */
static const uint8_t L_BYTES[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
};

static void fe_zero(fe *r)
{
    for (int i = 0; i < 5; i++)
        r->v[i] = 0;
}
static void fe_one(fe *r)
{
    fe_zero(r);
    r->v[0] = 1;
}

/* Carry-propagate so every limb is < 2^51 (value unchanged mod p;
 * the represented integer may still be >= p by a small multiple). */
static void fe_carry(fe *r)
{
    for (int round = 0; round < 6; round++) {
        uint64_t c;
        c = r->v[0] >> 51; r->v[0] &= MASK51; r->v[1] += c;
        c = r->v[1] >> 51; r->v[1] &= MASK51; r->v[2] += c;
        c = r->v[2] >> 51; r->v[2] &= MASK51; r->v[3] += c;
        c = r->v[3] >> 51; r->v[3] &= MASK51; r->v[4] += c;
        c = r->v[4] >> 51; r->v[4] &= MASK51; r->v[0] += c * 19;
        int done = 1;
        for (int i = 0; i < 5; i++)
            if (r->v[i] > MASK51)
                done = 0;
        if (done)
            break;
    }
}

static void fe_add(fe *r, const fe *a, const fe *b)
{
    fe x = *a, y = *b;
    fe_carry(&x);
    fe_carry(&y);
    for (int i = 0; i < 5; i++)
        r->v[i] = x.v[i] + y.v[i];
}

/* r = a - b + 2p (keeps limbs positive for a,b < 2^52 per limb). */
static void fe_sub(fe *r, const fe *a, const fe *b)
{
    fe x = *a, y = *b;
    fe_carry(&x);
    fe_carry(&y);
    r->v[0] = x.v[0] + ((1ULL << 52) - 38) - y.v[0];
    for (int i = 1; i < 5; i++)
        r->v[i] = x.v[i] + ((1ULL << 52) - 2) - y.v[i];
}

static void fe_neg(fe *r, const fe *a)
{
    fe z;
    fe_zero(&z);
    fe_sub(r, &z, a);
}

static void fe_mul(fe *r, const fe *a, const fe *b)
{
    /* Inputs are carried first so products fit __uint128 easily:
     * each partial sum is < 5 * (2^51)^2 * 19 < 2^109. */
    fe x = *a, y = *b;
    fe_carry(&x);
    fe_carry(&y);
    unsigned __int128 s[5] = {0, 0, 0, 0, 0};
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 5; j++) {
            unsigned __int128 prod =
                (unsigned __int128)x.v[i] * y.v[j];
            if (i + j < 5)
                s[i + j] += prod;
            else
                s[i + j - 5] += prod * 19;
        }
    for (int i = 0; i < 5; i++) {
        uint64_t carry = (uint64_t)(s[i] >> 51);
        r->v[i] = (uint64_t)s[i] & MASK51;
        if (i < 4)
            s[i + 1] += carry;
        else
            r->v[0] += carry * 19; /* wrap: 2^255 == 19 (mod p) */
    }
    fe_carry(r);
}

static void fe_sq(fe *r, const fe *a) { fe_mul(r, a, a); }

static void fe_mul_small(fe *r, const fe *a, uint64_t m)
{
    fe x = *a;
    fe_carry(&x);
    unsigned __int128 carry = 0;
    for (int i = 0; i < 5; i++) {
        unsigned __int128 cur = (unsigned __int128)x.v[i] * m + carry;
        r->v[i] = (uint64_t)cur & MASK51;
        carry = cur >> 51;
    }
    r->v[0] += (uint64_t)carry * 19;
    fe_carry(r);
}

/* Canonical encoding: reduce fully modulo p, little-endian bytes. */
static void fe_tobytes(uint8_t out[32], const fe *a)
{
    fe h = *a;
    fe_carry(&h);
    fe_carry(&h);
    /* p in radix 2^51. Subtract while h >= p (at most a few times
     * for our bounded inputs). */
    static const uint64_t p_limbs[5] = {
        (1ULL << 51) - 19, MASK51, MASK51, MASK51, MASK51
    };
    for (int iter = 0; iter < 8; iter++) {
        int ge = 1;
        for (int i = 4; i >= 0; i--) {
            if (h.v[i] != p_limbs[i]) {
                ge = h.v[i] > p_limbs[i];
                break;
            }
        }
        if (!ge)
            break;
        int64_t borrow = 0;
        for (int i = 0; i < 5; i++) {
            int64_t cur = (int64_t)h.v[i] - (int64_t)p_limbs[i] - borrow;
            if (cur < 0) {
                cur += (int64_t)1 << 51;
                borrow = 1;
            } else {
                borrow = 0;
            }
            h.v[i] = (uint64_t)cur;
        }
    }
    for (int i = 0; i < 32; i++)
        out[i] = 0;
    for (int i = 0; i < 5; i++) {
        int bitpos = i * 51;
        int bytepos = bitpos / 8;
        int shift = bitpos % 8;
        unsigned __int128 cur = (unsigned __int128)h.v[i] << shift;
        for (int j = 0; j < 8 && bytepos + j < 32; j++)
            out[bytepos + j] |= (uint8_t)(cur >> (8 * j));
    }
}

static int fe_iszero(const fe *a)
{
    uint8_t b[32];
    fe_tobytes(b, a);
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++)
        acc |= b[i];
    return acc == 0;
}

static int fe_equal(const fe *a, const fe *b)
{
    uint8_t ba[32], bb[32];
    fe_tobytes(ba, a);
    fe_tobytes(bb, b);
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++)
        acc |= (uint8_t)(ba[i] ^ bb[i]);
    return acc == 0;
}

static void fe_frombytes(fe *r, const uint8_t in[32])
{
    fe_zero(r);
    for (int i = 0; i < 5; i++) {
        int bitpos = i * 51;
        int bytepos = bitpos / 8;
        int shift = bitpos % 8;
        unsigned __int128 cur = 0;
        for (int j = 7; j >= 0; j--) {
            if (bytepos + j < 32)
                cur = (cur << 8) | in[bytepos + j];
        }
        r->v[i] = (uint64_t)(cur >> shift) & MASK51;
    }
}

/* r = a^exp, exp little-endian 32 bytes. */
static void fe_pow(fe *r, const fe *a, const uint8_t exp[32])
{
    fe result, base = *a;
    fe_one(&result);
    for (int i = 255; i >= 0; i--) {
        fe_sq(&result, &result);
        if ((exp[i / 8] >> (i % 8)) & 1)
            fe_mul(&result, &result, &base);
    }
    *r = result;
}

static void fe_inv(fe *r, const fe *a)
{
    /* p - 2 = 2^255 - 21 */
    static const uint8_t exp[32] = {
        0xeb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f
    };
    fe_pow(r, a, exp);
}

/* Decode a point: y with x sign bit. 0 ok, -1 malformed. */
static int point_decode(point *pt, const uint8_t in[32])
{
    int sign = (in[31] >> 7) & 1;
    uint8_t ybytes[32];
    for (int i = 0; i < 32; i++)
        ybytes[i] = in[i];
    ybytes[31] &= 0x7f;
    fe y;
    fe_frombytes(&y, ybytes);
    /* Canonical y < p: re-encoding must reproduce the input. */
    uint8_t check[32];
    fe_tobytes(check, &y);
    for (int i = 0; i < 32; i++)
        if (check[i] != ybytes[i])
            return -1;
    /* x^2 = (y^2 - 1) / (d y^2 + 1) */
    fe y2, u, v, one;
    fe_one(&one);
    fe_sq(&y2, &y);
    fe_sub(&u, &y2, &one);
    fe_mul(&v, &FE_D, &y2);
    fe_add(&v, &v, &one);
    /* x = u v^3 (u v^7)^((p-5)/8), (p-5)/8 = 2^252 - 3 */
    fe v2, v3, v7, uv7, x, t;
    fe_sq(&v2, &v);
    fe_mul(&v3, &v2, &v);
    fe_sq(&t, &v3);
    fe_mul(&v7, &t, &v);
    fe_mul(&uv7, &u, &v7);
    static const uint8_t exp[32] = {
        0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x0f
    };
    fe_pow(&x, &uv7, exp);
    fe_mul(&t, &u, &v3);
    fe_mul(&x, &x, &t);
    /* Check v x^2 == u, or == -u (then x *= I). */
    fe vx2, negu;
    fe_sq(&t, &x);
    fe_mul(&vx2, &v, &t);
    if (!fe_equal(&vx2, &u)) {
        fe_neg(&negu, &u);
        if (!fe_equal(&vx2, &negu))
            return -1;
        fe_mul(&x, &x, &FE_I);
    }
    if (fe_iszero(&x) && sign)
        return -1; /* RFC 8032: x=0 with sign bit set is invalid */
    uint8_t xbytes[32];
    fe_tobytes(xbytes, &x);
    if ((xbytes[0] & 1) != (uint8_t)sign)
        fe_neg(&x, &x);
    pt->x = x;
    pt->y = y;
    fe_one(&pt->z);
    fe_mul(&pt->t, &x, &y);
    return 0;
}

static void point_identity(point *pt)
{
    fe_zero(&pt->x);
    fe_one(&pt->y);
    fe_one(&pt->z);
    fe_zero(&pt->t);
}

static void point_base(point *pt)
{
    pt->x = FE_BX;
    pt->y = FE_BY;
    fe_one(&pt->z);
    fe_mul(&pt->t, &pt->x, &pt->y);
}

static void point_add(point *r, const point *p, const point *q)
{
    fe a, b, c, d, e, f, g, h, t1, t2;
    fe_sub(&t1, &p->y, &p->x);
    fe_sub(&t2, &q->y, &q->x);
    fe_mul(&a, &t1, &t2);
    fe_add(&t1, &p->y, &p->x);
    fe_add(&t2, &q->y, &q->x);
    fe_mul(&b, &t1, &t2);
    fe_mul(&t1, &p->t, &q->t);
    fe_mul(&c, &t1, &FE_D2);
    fe_mul(&t1, &p->z, &q->z);
    fe_mul_small(&d, &t1, 2);
    fe_sub(&e, &b, &a);
    fe_sub(&f, &d, &c);
    fe_add(&g, &d, &c);
    fe_add(&h, &b, &a);
    fe_mul(&r->x, &e, &f);
    fe_mul(&r->y, &g, &h);
    fe_mul(&r->t, &e, &h);
    fe_mul(&r->z, &f, &g);
}

static void point_double(point *r, const point *p)
{
    fe a, b, c, d, e, f, g, h, t;
    fe_sq(&a, &p->x);
    fe_sq(&b, &p->y);
    fe_sq(&t, &p->z);
    fe_mul_small(&c, &t, 2);
    fe_neg(&d, &a);
    fe_add(&t, &p->x, &p->y);
    fe_sq(&e, &t);
    fe_sub(&e, &e, &a);
    fe_sub(&e, &e, &b);
    fe_add(&g, &d, &b);
    fe_sub(&f, &g, &c);
    fe_sub(&h, &d, &b);
    fe_mul(&r->x, &e, &f);
    fe_mul(&r->y, &g, &h);
    fe_mul(&r->t, &e, &h);
    fe_mul(&r->z, &f, &g);
}

static void point_scalarmult(point *r, const point *p,
                             const uint8_t scalar[32])
{
    point result, addend = *p;
    point_identity(&result);
    for (int i = 0; i < 256; i++) {
        if ((scalar[i / 8] >> (i % 8)) & 1) {
            point tmp;
            point_add(&tmp, &result, &addend);
            result = tmp;
        }
        point tmp;
        point_double(&tmp, &addend);
        addend = tmp;
    }
    *r = result;
}

static void point_encode(uint8_t out[32], const point *pt)
{
    fe zinv, x, y;
    fe_inv(&zinv, &pt->z);
    fe_mul(&x, &pt->x, &zinv);
    fe_mul(&y, &pt->y, &zinv);
    fe_tobytes(out, &y);
    uint8_t xbytes[32];
    fe_tobytes(xbytes, &x);
    out[31] |= (uint8_t)((xbytes[0] & 1) << 7);
}

static int point_is_identity(const point *pt)
{
    uint8_t enc[32];
    point_encode(enc, pt);
    if (enc[0] != 1)
        return 0;
    for (int i = 1; i < 32; i++)
        if (enc[i] != 0)
            return 0;
    return 1;
}

static int point_is_small_order(const point *pt)
{
    point q = *pt;
    for (int i = 0; i < 3; i++) {
        point tmp;
        point_double(&tmp, &q);
        q = tmp;
    }
    return point_is_identity(&q);
}

/* Compare 32-byte little-endian integers: -1/0/1. */
static int cmp_le(const uint8_t a[32], const uint8_t b[32])
{
    for (int i = 31; i >= 0; i--) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

/* Reduce a 64-byte little-endian integer modulo L into 32 bytes. */
static void reduce_mod_l(uint8_t out[32], const uint8_t in[64])
{
    uint8_t rem[32] = {0};
    for (int i = 511; i >= 0; i--) {
        /* rem = 2*rem + bit */
        uint32_t carry = (uint32_t)((in[i / 8] >> (i % 8)) & 1);
        for (int j = 0; j < 32; j++) {
            uint32_t cur = ((uint32_t)rem[j] << 1) | carry;
            rem[j] = (uint8_t)cur;
            carry = cur >> 8;
        }
        if (cmp_le(rem, L_BYTES) >= 0) {
            int32_t borrow = 0;
            for (int j = 0; j < 32; j++) {
                int32_t cur = (int32_t)rem[j] - L_BYTES[j] - borrow;
                if (cur < 0) {
                    cur += 256;
                    borrow = 1;
                } else {
                    borrow = 0;
                }
                rem[j] = (uint8_t)cur;
            }
        }
    }
    for (int i = 0; i < 32; i++)
        out[i] = rem[i];
}

int ed25519_verify_parts(const uint8_t pubkey[ED25519_PUBKEY_SIZE],
                         const uint8_t sig[ED25519_SIG_SIZE],
                         const ed25519_part_t *parts, int nparts)
{
    if (!pubkey || !sig || nparts < 0 || (nparts > 0 && !parts))
        return -1;
    const uint8_t *r_bytes = sig;
    const uint8_t *s_bytes = sig + 32;
    if (cmp_le(s_bytes, L_BYTES) >= 0)
        return -1; /* S >= L: malleable, reject */
    point a, r;
    if (point_decode(&a, pubkey) != 0)
        return -1;
    if (point_decode(&r, r_bytes) != 0)
        return -1;
    if (point_is_small_order(&a) || point_is_small_order(&r))
        return -1;
    sha512_ctx_t ctx;
    sha512_init(&ctx);
    sha512_update(&ctx, r_bytes, 32);
    sha512_update(&ctx, pubkey, 32);
    for (int i = 0; i < nparts; i++)
        sha512_update(&ctx, parts[i].data, parts[i].len);
    uint8_t hash[64], k[32];
    sha512_final(&ctx, hash);
    reduce_mod_l(k, hash);
    point base, left, ka, right;
    point_base(&base);
    point_scalarmult(&left, &base, s_bytes);
    point_scalarmult(&ka, &a, k);
    point_add(&right, &r, &ka);
    uint8_t enc_left[32], enc_right[32];
    point_encode(enc_left, &left);
    point_encode(enc_right, &right);
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++)
        acc |= (uint8_t)(enc_left[i] ^ enc_right[i]);
    return acc == 0 ? 0 : -1;
}

int ed25519_verify(const uint8_t pubkey[ED25519_PUBKEY_SIZE],
                   const uint8_t sig[ED25519_SIG_SIZE],
                   const uint8_t *msg, uint64_t msg_len)
{
    ed25519_part_t part = {msg, msg_len};
    return ed25519_verify_parts(pubkey, sig, &part, 1);
}
