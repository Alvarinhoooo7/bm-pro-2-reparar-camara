/*
 * jpeg_enc.h - Codificador JPEG baseline minimo (sin dependencias) para vstream.
 *
 * Entrada: plano Y + plano UV intercalado 4:2:0 (NV12 o NV21), o solo Y (gris).
 * Salida : JPEG baseline (JFIF), color 4:2:0 o escala de grises.
 * Tablas de cuantizacion y Huffman estandar (ITU T.81 Anexo K), DCT flotante AAN.
 *
 * Uso:
 *   jpeg_enc_t enc;
 *   jpeg_enc_init(&enc, 60);                       // calidad 1..100
 *   size_t n = jpeg_enc_yuv420(&enc, y, y_stride, uv, uv_stride, uv_is_vu,
 *                              w, h, out, out_cap); // uv=NULL -> gris
 *   // n == 0 si out_cap no alcanza
 */
#ifndef JPEG_ENC_H
#define JPEG_ENC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

static const uint8_t jpg_zigzag[64] = { /* posicion zigzag -> indice natural */
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t jpg_std_lum_q[64] = { /* orden natural */
    16, 11, 10, 16, 24, 40, 51, 61,   12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56,   14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68,109,103, 77,   24, 35, 55, 64, 81,104,113, 92,
    49, 64, 78, 87,103,121,120,101,   72, 92, 95, 98,112,100,103, 99
};
static const uint8_t jpg_std_chr_q[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,   18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,   47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,   99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,   99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t jpg_dc_lum_bits[16] = {0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0};
static const uint8_t jpg_dc_chr_bits[16] = {0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0};
static const uint8_t jpg_dc_vals[12] = {0,1,2,3,4,5,6,7,8,9,10,11};

static const uint8_t jpg_ac_lum_bits[16] = {0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d};
static const uint8_t jpg_ac_lum_vals[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};
static const uint8_t jpg_ac_chr_bits[16] = {0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77};
static const uint8_t jpg_ac_chr_vals[162] = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
    0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
    0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
    0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
    0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
    0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

typedef struct {
    uint16_t code[256];
    uint8_t  size[256];
} jpg_huff_t;

typedef struct {
    uint8_t    qlum[64], qchr[64];      /* orden natural, ya escaladas por calidad */
    float      flum[64], fchr[64];      /* divisores para la DCT AAN */
    jpg_huff_t dc_lum, ac_lum, dc_chr, ac_chr;
} jpeg_enc_t;

typedef struct {
    uint8_t *out;
    size_t   pos, cap;
    uint32_t acc;
    int      nacc;
    int      overflow;
} jpg_bw_t;

static void jpg_build_huff(jpg_huff_t *h, const uint8_t bits[16], const uint8_t *vals) {
    memset(h, 0, sizeof(*h));
    uint16_t code = 0;
    int k = 0;
    for (int len = 1; len <= 16; len++) {
        for (int i = 0; i < bits[len - 1]; i++) {
            h->code[vals[k]] = code++;
            h->size[vals[k]] = (uint8_t)len;
            k++;
        }
        code <<= 1;
    }
}

static void jpg_scale_q(uint8_t *dst, const uint8_t *base, int quality) {
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    int s = quality < 50 ? 5000 / quality : 200 - quality * 2;
    for (int i = 0; i < 64; i++) {
        int v = (base[i] * s + 50) / 100;
        dst[i] = (uint8_t)(v < 1 ? 1 : v > 255 ? 255 : v);
    }
}

static void jpeg_enc_init(jpeg_enc_t *e, int quality) {
    static const float aan[8] = { 1.0f, 1.387039845f, 1.306562965f, 1.175875602f,
                                  1.0f, 0.785694958f, 0.541196100f, 0.275899379f };
    jpg_scale_q(e->qlum, jpg_std_lum_q, quality);
    jpg_scale_q(e->qchr, jpg_std_chr_q, quality);
    for (int r = 0; r < 8; r++)
        for (int c = 0; c < 8; c++) {
            e->flum[r * 8 + c] = 1.0f / ((float)e->qlum[r * 8 + c] * aan[r] * aan[c] * 8.0f);
            e->fchr[r * 8 + c] = 1.0f / ((float)e->qchr[r * 8 + c] * aan[r] * aan[c] * 8.0f);
        }
    jpg_build_huff(&e->dc_lum, jpg_dc_lum_bits, jpg_dc_vals);
    jpg_build_huff(&e->dc_chr, jpg_dc_chr_bits, jpg_dc_vals);
    jpg_build_huff(&e->ac_lum, jpg_ac_lum_bits, jpg_ac_lum_vals);
    jpg_build_huff(&e->ac_chr, jpg_ac_chr_bits, jpg_ac_chr_vals);
}

/* ---- escritura de bytes / bits ---- */

static inline void jpg_byte(jpg_bw_t *b, uint8_t v) {
    if (b->pos < b->cap) b->out[b->pos++] = v;
    else b->overflow = 1;
}

static inline void jpg_word(jpg_bw_t *b, uint16_t v) {
    jpg_byte(b, (uint8_t)(v >> 8));
    jpg_byte(b, (uint8_t)v);
}

static inline void jpg_bits(jpg_bw_t *b, uint32_t code, int n) {
    b->acc = (b->acc << n) | (code & ((1u << n) - 1u));
    b->nacc += n;
    while (b->nacc >= 8) {
        uint8_t c = (uint8_t)(b->acc >> (b->nacc - 8));
        jpg_byte(b, c);
        if (c == 0xFF) jpg_byte(b, 0x00);   /* byte stuffing */
        b->nacc -= 8;
    }
}

static void jpg_flush_bits(jpg_bw_t *b) {
    if (b->nacc > 0) jpg_bits(b, 0x7F, 8 - b->nacc);  /* rellenar con unos */
}

/* ---- DCT flotante AAN (jfdctflt) sobre 8 valores con paso 'st' ---- */

static inline void jpg_dct1d(float *d, int st) {
    float t0 = d[0*st] + d[7*st], t7 = d[0*st] - d[7*st];
    float t1 = d[1*st] + d[6*st], t6 = d[1*st] - d[6*st];
    float t2 = d[2*st] + d[5*st], t5 = d[2*st] - d[5*st];
    float t3 = d[3*st] + d[4*st], t4 = d[3*st] - d[4*st];

    float t10 = t0 + t3, t13 = t0 - t3;
    float t11 = t1 + t2, t12 = t1 - t2;
    d[0*st] = t10 + t11;
    d[4*st] = t10 - t11;
    float z1 = (t12 + t13) * 0.707106781f;
    d[2*st] = t13 + z1;
    d[6*st] = t13 - z1;

    t10 = t4 + t5; t11 = t5 + t6; t12 = t6 + t7;
    float z5 = (t10 - t12) * 0.382683433f;
    float z2 = 0.541196100f * t10 + z5;
    float z4 = 1.306562965f * t12 + z5;
    float z3 = t11 * 0.707106781f;
    float z11 = t7 + z3, z13 = t7 - z3;
    d[5*st] = z13 + z2;
    d[3*st] = z13 - z2;
    d[1*st] = z11 + z4;
    d[7*st] = z11 - z4;
}

static inline int jpg_nbits(int v) {
    if (v < 0) v = -v;
    int n = 0;
    while (v) { n++; v >>= 1; }
    return n;
}

/* Codifica un bloque 8x8 (muestras ya con -128). Devuelve el nuevo DC. */
static int jpg_block(jpg_bw_t *b, float blk[64], const float *fdiv, int prev_dc,
                     const jpg_huff_t *dc, const jpg_huff_t *ac) {
    for (int r = 0; r < 8; r++) jpg_dct1d(blk + r * 8, 1);
    for (int c = 0; c < 8; c++) jpg_dct1d(blk + c, 8);

    int q[64];
    for (int i = 0; i < 64; i++) {
        float v = blk[i] * fdiv[i];
        int iv = (int)(v < 0 ? v - 0.5f : v + 0.5f);
        if (iv > 1023) iv = 1023;
        if (iv < -1023) iv = -1023;
        q[i] = iv;
    }

    /* DC */
    int diff = q[0] - prev_dc;
    int n = jpg_nbits(diff);
    jpg_bits(b, dc->code[n], dc->size[n]);
    if (n) jpg_bits(b, (uint32_t)(diff < 0 ? diff - 1 : diff), n);

    /* AC */
    int run = 0;
    for (int k = 1; k < 64; k++) {
        int v = q[jpg_zigzag[k]];
        if (v == 0) { run++; continue; }
        while (run > 15) {
            jpg_bits(b, ac->code[0xF0], ac->size[0xF0]);   /* ZRL */
            run -= 16;
        }
        n = jpg_nbits(v);
        int sym = (run << 4) | n;
        jpg_bits(b, ac->code[sym], ac->size[sym]);
        jpg_bits(b, (uint32_t)(v < 0 ? v - 1 : v), n);
        run = 0;
    }
    if (run > 0) jpg_bits(b, ac->code[0x00], ac->size[0x00]);   /* EOB */
    return q[0];
}

/* Carga un bloque 8x8 de un plano de 1 byte por muestra (paso 'pix'), repitiendo el borde */
static inline void jpg_load(float blk[64], const uint8_t *p, int stride, int pix,
                            int x0, int y0, int w, int h) {
    for (int y = 0; y < 8; y++) {
        int sy = y0 + y; if (sy >= h) sy = h - 1;
        const uint8_t *row = p + (size_t)sy * stride;
        for (int x = 0; x < 8; x++) {
            int sx = x0 + x; if (sx >= w) sx = w - 1;
            blk[y * 8 + x] = (float)row[sx * pix] - 128.0f;
        }
    }
}

static void jpg_write_dht(jpg_bw_t *b, uint8_t cls_id, const uint8_t bits[16], const uint8_t *vals) {
    int n = 0;
    for (int i = 0; i < 16; i++) n += bits[i];
    jpg_byte(b, cls_id);
    for (int i = 0; i < 16; i++) jpg_byte(b, bits[i]);
    for (int i = 0; i < n; i++) jpg_byte(b, vals[i]);
}

static size_t jpeg_enc_yuv420(const jpeg_enc_t *e,
                              const uint8_t *y, int y_stride,
                              const uint8_t *uv, int uv_stride, int uv_is_vu,
                              int w, int h, uint8_t *out, size_t out_cap) {
    jpg_bw_t b = { out, 0, out_cap, 0, 0, 0 };
    int color = uv != NULL;
    int nc = color ? 3 : 1;

    /* SOI + APP0 JFIF */
    jpg_word(&b, 0xFFD8);
    jpg_word(&b, 0xFFE0); jpg_word(&b, 16);
    jpg_byte(&b, 'J'); jpg_byte(&b, 'F'); jpg_byte(&b, 'I'); jpg_byte(&b, 'F'); jpg_byte(&b, 0);
    jpg_byte(&b, 1); jpg_byte(&b, 1); jpg_byte(&b, 0);
    jpg_word(&b, 1); jpg_word(&b, 1); jpg_byte(&b, 0); jpg_byte(&b, 0);

    /* DQT */
    jpg_word(&b, 0xFFDB); jpg_word(&b, (uint16_t)(2 + 65 * (color ? 2 : 1)));
    jpg_byte(&b, 0x00);
    for (int i = 0; i < 64; i++) jpg_byte(&b, e->qlum[jpg_zigzag[i]]);
    if (color) {
        jpg_byte(&b, 0x01);
        for (int i = 0; i < 64; i++) jpg_byte(&b, e->qchr[jpg_zigzag[i]]);
    }

    /* SOF0 */
    jpg_word(&b, 0xFFC0); jpg_word(&b, (uint16_t)(8 + 3 * nc));
    jpg_byte(&b, 8); jpg_word(&b, (uint16_t)h); jpg_word(&b, (uint16_t)w); jpg_byte(&b, (uint8_t)nc);
    jpg_byte(&b, 1); jpg_byte(&b, color ? 0x22 : 0x11); jpg_byte(&b, 0);
    if (color) {
        jpg_byte(&b, 2); jpg_byte(&b, 0x11); jpg_byte(&b, 1);
        jpg_byte(&b, 3); jpg_byte(&b, 0x11); jpg_byte(&b, 1);
    }

    /* DHT */
    int len = 2 + (17 + 12) + (17 + 162);
    if (color) len += (17 + 12) + (17 + 162);
    jpg_word(&b, 0xFFC4); jpg_word(&b, (uint16_t)len);
    jpg_write_dht(&b, 0x00, jpg_dc_lum_bits, jpg_dc_vals);
    jpg_write_dht(&b, 0x10, jpg_ac_lum_bits, jpg_ac_lum_vals);
    if (color) {
        jpg_write_dht(&b, 0x01, jpg_dc_chr_bits, jpg_dc_vals);
        jpg_write_dht(&b, 0x11, jpg_ac_chr_bits, jpg_ac_chr_vals);
    }

    /* SOS */
    jpg_word(&b, 0xFFDA); jpg_word(&b, (uint16_t)(6 + 2 * nc)); jpg_byte(&b, (uint8_t)nc);
    jpg_byte(&b, 1); jpg_byte(&b, 0x00);
    if (color) { jpg_byte(&b, 2); jpg_byte(&b, 0x11); jpg_byte(&b, 3); jpg_byte(&b, 0x11); }
    jpg_byte(&b, 0); jpg_byte(&b, 63); jpg_byte(&b, 0);

    float blk[64];
    int dcy = 0, dcu = 0, dcv = 0;
    if (!color) {
        for (int by = 0; by < h; by += 8)
            for (int bx = 0; bx < w; bx += 8) {
                jpg_load(blk, y, y_stride, 1, bx, by, w, h);
                dcy = jpg_block(&b, blk, e->flum, dcy, &e->dc_lum, &e->ac_lum);
            }
    } else {
        int cw = w / 2, ch = h / 2;
        const uint8_t *pu = uv + (uv_is_vu ? 1 : 0);   /* Cb */
        const uint8_t *pv = uv + (uv_is_vu ? 0 : 1);   /* Cr */
        for (int my = 0; my < h; my += 16)
            for (int mx = 0; mx < w; mx += 16) {
                for (int k = 0; k < 4; k++) {
                    jpg_load(blk, y, y_stride, 1, mx + (k & 1) * 8, my + (k >> 1) * 8, w, h);
                    dcy = jpg_block(&b, blk, e->flum, dcy, &e->dc_lum, &e->ac_lum);
                }
                jpg_load(blk, pu, uv_stride, 2, mx / 2, my / 2, cw, ch);
                dcu = jpg_block(&b, blk, e->fchr, dcu, &e->dc_chr, &e->ac_chr);
                jpg_load(blk, pv, uv_stride, 2, mx / 2, my / 2, cw, ch);
                dcv = jpg_block(&b, blk, e->fchr, dcv, &e->dc_chr, &e->ac_chr);
            }
    }
    jpg_flush_bits(&b);
    jpg_word(&b, 0xFFD9);
    return b.overflow ? 0 : b.pos;
}

#endif /* JPEG_ENC_H */
