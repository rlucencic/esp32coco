/*
 * Sound: the 6-bit DAC (PIA1 PA2-7) through the analogue mux when the
 * sound is enabled (PIA1 CB2; the mux on the DAC, the cassette or the
 * cartridge), the single-bit sound (PIA1 PB1), and Orchestra-90cc stereo
 * 8-bit DACs ($FF7A right, $FF7B left). Levels are averaged over each half
 * scan line (two samples a line, COCO_AUDIO_HZ), DC blockers take out the
 * resting levels, and stereo samples wait in a ring for the speaker's task.
 */
#include "coco_internal.h"

#define SAMPLE_TICKS    (LINE_TICKS / 2)
#define RING            8192

static struct {
    bool enabled, silent;
    bool orch_active;
    uint8_t orch_l, orch_r;             /* Orchestra-90: $FF7B left, $FF7A right */
    int level_l, level_r;
    uint64_t last, sample_end;
    int32_t acc_l, acc_r;               /* level x ticks: fits (no 64-bit division) */
    int32_t dc_xl, dc_yl;               /* left DC blocker, x 256 */
    int32_t dc_xr, dc_yr;               /* right DC blocker, x 256 */
    int16_t *ring;                      /* RING stereo frames (2 * RING samples), in PSRAM */
    volatile uint32_t head, tail;
} snd;

static int base_level(void)
{
    int level = 0;
    if (pia_c2(1, 1)) {
        int mux = (pia_c2(0, 0) ? 1 : 0) | (pia_c2(0, 1) ? 2 : 0);
        if (mux == 0) {
            level = (pia_output(1, 0) >> 2) - 32;
        } else if (mux == 1) {
            level = cas_audio() - 32;
        }
    }
    level *= 512;
    if ((pia[1].ddr[1] & 0x02) && (pia[1].out[1] & 0x02)) {
        level += 6000;
    }
    return level;
}

static inline int16_t clamp16(int s)
{
    if (s > 32767) return 32767;
    if (s < -32768) return -32768;
    return (int16_t)s;
}

static void emit(int xl, int xr)
{
    /* y = x - x' + 0.996 y' */
    int32_t yl = (xl - snd.dc_xl) * 256 + (snd.dc_yl * 255) / 256;
    snd.dc_xl = xl;
    snd.dc_yl = yl;
    int32_t yr = (xr - snd.dc_xr) * 256 + (snd.dc_yr * 255) / 256;
    snd.dc_xr = xr;
    snd.dc_yr = yr;
    if (!snd.enabled || snd.silent) {
        return;
    }
    uint32_t head = snd.head;
    if (snd.ring && head - __atomic_load_n(&snd.tail, __ATOMIC_ACQUIRE) < RING) {
        uint32_t idx = (head % RING) * 2;
        snd.ring[idx] = clamp16(yl / 256);
        snd.ring[idx + 1] = clamp16(yr / 256);
        __atomic_store_n(&snd.head, head + 1, __ATOMIC_RELEASE);
    }
}

static void COCO_HOT advance(uint64_t now)
{
    while (now >= snd.sample_end) {
        int32_t dt = (int32_t)(snd.sample_end - snd.last);
        snd.acc_l += snd.level_l * dt;
        snd.acc_r += snd.level_r * dt;
        emit(snd.acc_l / SAMPLE_TICKS, snd.acc_r / SAMPLE_TICKS);
        snd.acc_l = snd.acc_r = 0;
        snd.last = snd.sample_end;
        snd.sample_end += SAMPLE_TICKS;
    }
    int32_t dt = (int32_t)(now - snd.last);
    snd.acc_l += snd.level_l * dt;
    snd.acc_r += snd.level_r * dt;
    snd.last = now;
}

void sound_reset(void)
{
    if (!snd.ring) {
        snd.ring = coco_calloc(RING * 2, sizeof(int16_t));
    }
    snd.last = coco_now();
    snd.sample_end = snd.last + SAMPLE_TICKS;
    snd.acc_l = snd.acc_r = 0;
    snd.level_l = snd.level_r = 0;
    snd.dc_xl = snd.dc_yl = 0;
    snd.dc_xr = snd.dc_yr = 0;
    snd.orch_active = false;
    snd.orch_l = snd.orch_r = 0x80;
}

void COCO_HOT sound_update(void)
{
    int base = base_level();
    int l = base + (snd.orch_active ? ((int)snd.orch_l - 128) * 128 : 0);
    int r = base + (snd.orch_active ? ((int)snd.orch_r - 128) * 128 : 0);
    if (l != snd.level_l || r != snd.level_r) {
        advance(coco_now());
        snd.level_l = l;
        snd.level_r = r;
    }
}

void COCO_HOT sound_orch90_write(uint16_t addr, uint8_t v)
{
    snd.orch_active = true;
    if (addr == 0xFF7B) {
        snd.orch_l = v;
    } else if (addr == 0xFF7A) {
        snd.orch_r = v;
    }
    sound_update();
}

void COCO_HOT sound_line_end(void)
{
    advance(coco.line_tick + LINE_TICKS);
}

/* The sound's lines, and what was played over the last 2048 samples: its
 * loudness and its pitch, from the crossings of a third of its peak either
 * way (the DC blocker's output swings around 0)
 */
void sound_get_state(coco_chips_t *c)
{
    c->dac = pia_output(1, 0) >> 2;
    c->sound_on = pia_c2(1, 1);
    c->mux = (pia_c2(0, 0) ? 1 : 0) | (pia_c2(0, 1) ? 2 : 0);
    c->single_bit = (pia[1].ddr[1] & 0x02) && (pia[1].out[1] & 0x02);
    c->orch90 = snd.orch_active;
    enum { N = 2048 };
    if (!snd.enabled || !snd.ring) {
        return;
    }
    uint32_t head = __atomic_load_n(&snd.head, __ATOMIC_ACQUIRE);
    int peak = 0;
    for (int i = 0; i < N; i++) {
        uint32_t idx = ((head - N + i) % RING) * 2;
        int s = ((int)snd.ring[idx] + (int)snd.ring[idx + 1]) / 2;
        peak = s > peak ? s : -s > peak ? -s : peak;
    }
    if (peak < 256) {
        return;
    }
    int threshold = peak / 3, side = 0, crossings = 0, first = 0, last = 0;
    for (int i = 0; i < N; i++) {
        uint32_t idx = ((head - N + i) % RING) * 2;
        int s = ((int)snd.ring[idx] + (int)snd.ring[idx + 1]) / 2;
        int now = s > threshold ? 1 : s < -threshold ? -1 : side;
        if (now != side && side != 0) {
            if (crossings++ == 0) {
                first = i;
            }
            last = i;
        }
        side = now;
    }
    c->loudness = (uint8_t)(peak >= 16384 ? 100 : peak * 100 / 16384);
    if (crossings >= 3) {
        c->hz = (uint16_t)((uint32_t)(crossings - 1) * COCO_AUDIO_HZ / (2u * (uint32_t)(last - first)));
    }
}

void coco_audio_enable(bool enable)
{
    snd.enabled = enable;
}

void sound_silent(bool silent)
{
    snd.silent = silent;
}

int coco_audio_render(int16_t *dst, int frames)
{
    uint32_t tail = snd.tail;
    uint32_t head = __atomic_load_n(&snd.head, __ATOMIC_ACQUIRE);
    int n = 0;
    while (n < frames && tail != head) {
        uint32_t idx = (tail % RING) * 2;
        *dst++ = snd.ring[idx];
        *dst++ = snd.ring[idx + 1];
        tail++;
        n++;
    }
    __atomic_store_n(&snd.tail, tail, __ATOMIC_RELEASE);
    return n;
}

int coco_audio_pending(void)
{
    return (int)(__atomic_load_n(&snd.head, __ATOMIC_ACQUIRE) - __atomic_load_n(&snd.tail, __ATOMIC_ACQUIRE));
}
