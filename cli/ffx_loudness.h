/* ffx - integrated loudness (ITU-R BS.1770-4 / EBU R128) for ReplayGain 2.0.
 * K-weighting (shelf + high-pass), 400 ms blocks with 75 % overlap, absolute
 * gate -70 LUFS, relative gate -10 LU. Reference level -18 LUFS. Included once
 * by ffx_cli.c. */
#include <math.h>

#define RG_REFERENCE (-18.0)
#define RG_PI 3.14159265358979323846

typedef struct {
    int ch;
    double weight[32];
    double b[2][3], a[2][3];       /* the two biquads */
    double z[32][2][2];            /* transposed direct form II state */
    uint32_t sub_len, sub_pos;     /* 100 ms sub-blocks */
    double sub_acc, sub[3];
    int nsub;
    double *blocks; size_t nb, cap;   /* mean square of every 400 ms block */
    double peak;
    double scale;                  /* integer -> [-1, 1) */
    int is_float;
} meter;

static void meter_init(meter *m, const ffx_info *i) {
    memset(m, 0, sizeof *m);
    const double fs = (double)i->sample_rate;
    /* pre-filter (high shelf), coefficients from BS.1770 re-derived for fs */
    double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
    double K = tan(RG_PI * f0 / fs), Vh = pow(10.0, G / 20.0), Vb = pow(Vh, 0.4996667741545416);
    double a0 = 1.0 + K / Q + K * K;
    m->b[0][0] = (Vh + Vb * K / Q + K * K) / a0; m->b[0][1] = 2.0 * (K * K - Vh) / a0; m->b[0][2] = (Vh - Vb * K / Q + K * K) / a0;
    m->a[0][1] = 2.0 * (K * K - 1.0) / a0; m->a[0][2] = (1.0 - K / Q + K * K) / a0;
    /* RLB high-pass */
    f0 = 38.13547087602444; Q = 0.5003270373238773; K = tan(RG_PI * f0 / fs);
    a0 = 1.0 + K / Q + K * K;
    m->b[1][0] = 1.0; m->b[1][1] = -2.0; m->b[1][2] = 1.0;
    m->a[1][1] = 2.0 * (K * K - 1.0) / a0; m->a[1][2] = (1.0 - K / Q + K * K) / a0;
    m->ch = i->channels;
    /* channel weights: LFE excluded, surrounds +1.5 dB */
    uint32_t mask = i->channel_mask;
    if (!mask && i->channels == 6) mask = 0x3F;   /* assume 5.1 */
    if (!mask && i->channels == 8) mask = 0x63F;  /* assume 7.1 */
    for (int c = 0, bit = 0; c < m->ch; c++) {
        double w = 1.0;
        if (mask) {
            while (bit < 32 && !(mask & (1u << bit))) bit++;
            if (bit == 3) w = 0.0;                                       /* LFE */
            else if (bit == 4 || bit == 5 || bit == 9 || bit == 10) w = 1.41;  /* back / side */
            bit++;
        }
        m->weight[c] = w;
    }
    m->sub_len = (i->sample_rate + 5) / 10;
    m->is_float = i->sample_type == FFX_TYPE_FLOAT;
    m->scale = m->is_float ? 1.0 : 1.0 / (double)(1u << (i->bits - 1));
}

static void meter_block(meter *m) {
    double e = m->sub_acc;
    m->sub_acc = 0;
    if (m->nsub == 3) {
        double ms = (m->sub[0] + m->sub[1] + m->sub[2] + e) / (4.0 * m->sub_len);
        if (m->nb == m->cap) {
            size_t c = m->cap ? m->cap * 2 : 1024;
            double *q = (double *)realloc(m->blocks, c * sizeof(double));
            if (!q) return;
            m->blocks = q; m->cap = c;
        }
        m->blocks[m->nb++] = ms;
        m->sub[0] = m->sub[1]; m->sub[1] = m->sub[2]; m->sub[2] = e;
    } else m->sub[m->nsub++] = e;
}

/* interleaved samples in codec representation */
static void meter_feed(meter *m, const int32_t *s, uint32_t frames) {
    const int C = m->ch;
    for (uint32_t f = 0; f < frames; f++, s += C) {
        double acc = 0;
        for (int c = 0; c < C; c++) {
            double x;
            if (m->is_float) { float v; memcpy(&v, &s[c], 4); x = v; if (!(x == x) || x > 1e30 || x < -1e30) x = 0; }
            else x = s[c] * m->scale;
            double ax = fabs(x);
            if (ax > m->peak) m->peak = ax;
            double (*z)[2] = m->z[c];
            double y = m->b[0][0] * x + z[0][0];
            z[0][0] = m->b[0][1] * x - m->a[0][1] * y + z[0][1];
            z[0][1] = m->b[0][2] * x - m->a[0][2] * y;
            double y2 = m->b[1][0] * y + z[1][0];
            z[1][0] = m->b[1][1] * y - m->a[1][1] * y2 + z[1][1];
            z[1][1] = m->b[1][2] * y - m->a[1][2] * y2;
            acc += m->weight[c] * y2 * y2;
        }
        m->sub_acc += acc;
        if (++m->sub_pos == m->sub_len) { m->sub_pos = 0; meter_block(m); }
    }
}

/* gated loudness of a set of blocks (LUFS); -HUGE_VAL if nothing passes the gate */
static double gated_loudness(const double *const *sets, const size_t *counts, int nsets) {
    const double abs_gate = pow(10.0, (-70.0 + 0.691) / 10.0);
    double sum = 0; size_t n = 0;
    for (int s = 0; s < nsets; s++) for (size_t k = 0; k < counts[s]; k++) if (sets[s][k] > abs_gate) { sum += sets[s][k]; n++; }
    if (!n) return -HUGE_VAL;
    double rel_gate = sum / n * pow(10.0, -10.0 / 10.0);
    double gate = rel_gate > abs_gate ? rel_gate : abs_gate;
    sum = 0; n = 0;
    for (int s = 0; s < nsets; s++) for (size_t k = 0; k < counts[s]; k++) if (sets[s][k] > gate) { sum += sets[s][k]; n++; }
    if (!n) return -HUGE_VAL;
    return -0.691 + 10.0 * log10(sum / n);
}

static double meter_loudness(const meter *m) {
    const double *s = m->blocks;
    return gated_loudness(&s, &m->nb, 1);
}

static void meter_free(meter *m) { free(m->blocks); m->blocks = NULL; m->nb = m->cap = 0; }
