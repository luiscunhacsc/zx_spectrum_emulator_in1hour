#ifndef AY8912_H
#define AY8912_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
    uint8_t  regs[16];
    uint8_t  selected_reg;

    /* Tone Counters & Outputs */
    uint16_t tone_cnt[3];
    uint8_t  tone_out[3];

    /* Noise Generator */
    uint16_t noise_cnt;
    uint32_t noise_lfsr;
    uint8_t  noise_out;

    /* Envelope Generator */
    uint16_t env_cnt;
    uint8_t  env_step;
    int8_t   env_dir;
    uint8_t  env_vol;
    bool     env_hold;
    bool     env_alt;
    bool     env_attack;
    bool     env_cont;
    bool     env_holding;

    /* Clock Divider */
    uint32_t tick_accum;
} ay8912_t;

/* Logarithmic DAC Volume Curve (16 steps) */
static const uint16_t ay_vol_table[16] = {
    0, 85, 120, 170, 240, 340, 480, 680,
    960, 1360, 1920, 2720, 3840, 5440, 7680, 10800
};

static inline void ay_init(ay8912_t *ay) {
    memset(ay, 0, sizeof(ay8912_t));
    ay->noise_lfsr = 1;
}

static inline void ay_write_reg(ay8912_t *ay, uint8_t reg, uint8_t val) {
    reg &= 0x0F;
    ay->regs[reg] = val;

    if (reg == 13) {
        ay->env_cnt = 0;
        ay->env_step = 0;
        ay->env_holding = false;
        ay->env_cont   = (val & 0x08) != 0;
        ay->env_attack = (val & 0x04) != 0;
        ay->env_alt    = (val & 0x02) != 0;
        ay->env_hold   = (val & 0x01) != 0;
        ay->env_dir    = ay->env_attack ? 1 : -1;
        ay->env_vol    = ay->env_attack ? 0 : 15;
    }
}

static inline int16_t ay_step(ay8912_t *ay, uint32_t cpu_tstates) {
    ay->tick_accum += cpu_tstates;
    while (ay->tick_accum >= 16) {
        ay->tick_accum -= 16;

        for (int ch = 0; ch < 3; ch++) {
            uint16_t period = ay->regs[ch * 2] | ((ay->regs[ch * 2 + 1] & 0x0F) << 8);
            if (period == 0) period = 1;
            if (++ay->tone_cnt[ch] >= period) {
                ay->tone_cnt[ch] = 0;
                ay->tone_out[ch] ^= 1;
            }
        }

        uint16_t noise_period = (ay->regs[6] & 0x1F) * 2;
        if (noise_period == 0) noise_period = 2;
        if (++ay->noise_cnt >= noise_period) {
            ay->noise_cnt = 0;
            uint32_t bit = ((ay->noise_lfsr >> 0) ^ (ay->noise_lfsr >> 3)) & 1;
            ay->noise_lfsr = (ay->noise_lfsr >> 1) | (bit << 16);
            ay->noise_out = ay->noise_lfsr & 1;
        }

        uint16_t env_period = ay->regs[11] | (ay->regs[12] << 8);
        if (env_period == 0) env_period = 1;
        if (!ay->env_holding && ++ay->env_cnt >= env_period) {
            ay->env_cnt = 0;
            ay->env_vol += ay->env_dir;
            if (ay->env_vol > 15) {
                if (!ay->env_cont) {
                    ay->env_vol = 0;
                    ay->env_holding = true;
                } else if (ay->env_hold) {
                    ay->env_vol = ay->env_alt ? (ay->env_attack ? 0 : 15) : (ay->env_attack ? 15 : 0);
                    ay->env_holding = true;
                } else {
                    if (ay->env_alt) {
                        ay->env_dir = -ay->env_dir;
                        ay->env_vol = (ay->env_dir > 0) ? 0 : 15;
                    } else {
                        ay->env_vol = ay->env_attack ? 0 : 15;
                    }
                }
            }
        }
    }

    uint8_t mixer = ay->regs[7];
    int32_t mix = 0;
    for (int ch = 0; ch < 3; ch++) {
        bool tone_disabled  = (mixer & (1 << ch)) != 0;
        bool noise_disabled = (mixer & (1 << (ch + 3))) != 0;

        if (tone_disabled && noise_disabled) continue;

        bool out = (tone_disabled || ay->tone_out[ch]) &&
                   (noise_disabled || ay->noise_out);
        uint8_t amp_reg = ay->regs[8 + ch];
        uint8_t vol = (amp_reg & 0x10) ? ay->env_vol : (amp_reg & 0x0F);
        int32_t amplitude = ay_vol_table[vol];
        mix += out ? amplitude : -amplitude;
    }
    return (int16_t)mix;
}

#endif /* AY8912_H */
