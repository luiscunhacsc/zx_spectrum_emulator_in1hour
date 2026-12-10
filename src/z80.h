#ifndef Z80_H
#define Z80_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Status Flag Masks (F Register) */
#define Z80_FLAG_C  0x01  /* Carry */
#define Z80_FLAG_N  0x02  /* Add/Subtract */
#define Z80_FLAG_PV 0x04  /* Parity / Overflow */
#define Z80_FLAG_X  0x08  /* Undocumented Bit 3 (F3) */
#define Z80_FLAG_H  0x10  /* Half Carry */
#define Z80_FLAG_Y  0x20  /* Undocumented Bit 5 (F5) */
#define Z80_FLAG_Z  0x40  /* Zero */
#define Z80_FLAG_S  0x80  /* Sign */

/* Hardware Bus Callback Signatures */
typedef uint8_t (*z80_mem_read_fn)(void *userdata, uint16_t addr);
typedef void    (*z80_mem_write_fn)(void *userdata, uint16_t addr, uint8_t val);
typedef uint8_t (*z80_io_read_fn)(void *userdata, uint16_t port);
typedef void    (*z80_io_write_fn)(void *userdata, uint16_t port, uint8_t val);

typedef struct {
    /* Main Register Set */
    union { struct { uint8_t f, a; }; uint16_t af; };
    union { struct { uint8_t c, b; }; uint16_t bc; };
    union { struct { uint8_t e, d; }; uint16_t de; };
    union { struct { uint8_t l, h; }; uint16_t hl; };

    /* Alternate (Shadow) Register Set */
    union { struct { uint8_t f_, a_; }; uint16_t af_; };
    union { struct { uint8_t c_, b_; }; uint16_t bc_; };
    union { struct { uint8_t e_, d_; }; uint16_t de_; };
    union { struct { uint8_t l_, h_; }; uint16_t hl_; };

    /* Index & Special Registers */
    union { struct { uint8_t ixl, ixh; }; uint16_t ix; };
    union { struct { uint8_t iyl, iyh; }; uint16_t iy; };
    uint16_t sp;
    uint16_t pc;
    uint16_t wz;      /* Internal MEMPTR register */
    uint8_t  i;       /* Interrupt Vector Base */
    uint8_t  r;       /* Memory Refresh Counter */

    /* Interrupt & Execution State */
    uint8_t  im;      /* Interrupt Mode (0, 1, or 2) */
    bool     iff1;    /* Interrupt Flip-Flop 1 */
    bool     iff2;    /* Interrupt Flip-Flop 2 */
    bool     halted;  /* HALT state */
    bool     ei_delay;/* Delay interrupt check by 1 instruction after EI */

    /* External Hardware Lines */
    bool     int_line;
    uint8_t  int_data;/* Data bus value during IM 0 / IM 2 ACK */
    bool     nmi_line;
    bool     nmi_pending;

    /* Cycle Counter */
    uint64_t cycles;

    /* System Integration Hooks */
    void            *userdata;
    z80_mem_read_fn  mem_read;
    z80_mem_write_fn mem_write;
    z80_io_read_fn   io_read;
    z80_io_write_fn  io_write;
} z80_t;

/* Core Lifecycle & Execution */
void     z80_init(z80_t *cpu);
void     z80_reset(z80_t *cpu);
uint32_t z80_step(z80_t *cpu);
uint64_t z80_run(z80_t *cpu, uint64_t target_cycles);

/* Interrupt Triggers */
void     z80_set_int(z80_t *cpu, bool active, uint8_t data_bus);
void     z80_trigger_nmi(z80_t *cpu);

#ifdef __cplusplus
}
#endif

#endif /* Z80_H */
