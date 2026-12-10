#include "z80.h"
#include <string.h>

/* Precomputed Sign, Zero, Undocumented X/Y, and Parity Table */
static uint8_t sz53p_table[256];
static bool tables_initialized = false;

static void init_tables(void) {
    if (tables_initialized) return;
    for (int i = 0; i < 256; i++) {
        uint8_t p = 0;
        for (int b = 0; b < 8; b++) {
            if (i & (1 << b)) p++;
        }
        uint8_t flags = (i & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X));
        if (i == 0) flags |= Z80_FLAG_Z;
        if ((p & 1) == 0) flags |= Z80_FLAG_PV;
        sz53p_table[i] = flags;
    }
    tables_initialized = true;
}

/* Bus Access Helpers */
static inline uint8_t rb(z80_t *c, uint16_t addr) {
    return c->mem_read ? c->mem_read(c->userdata, addr) : 0xFF;
}

static inline void wb(z80_t *c, uint16_t addr, uint8_t val) {
    if (c->mem_write) c->mem_write(c->userdata, addr, val);
}

static inline uint16_t rw(z80_t *c, uint16_t addr) {
    uint8_t lo = rb(c, addr);
    uint8_t hi = rb(c, addr + 1);
    return (uint16_t)((hi << 8) | lo);
}

static inline void ww(z80_t *c, uint16_t addr, uint16_t val) {
    wb(c, addr, (uint8_t)(val & 0xFF));
    wb(c, addr + 1, (uint8_t)(val >> 8));
}

static inline uint8_t fetch8(z80_t *c) {
    return rb(c, c->pc++);
}

static inline uint16_t fetch16(z80_t *c) {
    uint16_t v = rw(c, c->pc);
    c->pc += 2;
    return v;
}

static inline void push16(z80_t *c, uint16_t val) {
    c->sp -= 2;
    ww(c, c->sp, val);
}

static inline uint16_t pop16(z80_t *c) {
    uint16_t v = rw(c, c->sp);
    c->sp += 2;
    return v;
}

static inline void inc_r(z80_t *c) {
    c->r = (c->r & 0x80) | ((c->r + 1) & 0x7F);
}

/* ALU Operations */
static inline void alu_add(z80_t *c, uint8_t val, uint8_t carry) {
    uint16_t res = c->a + val + carry;
    uint8_t res8 = (uint8_t)res;
    uint8_t f = (res8 & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X));
    if (res8 == 0) f |= Z80_FLAG_Z;
    if (res & 0x100) f |= Z80_FLAG_C;
    if (((c->a ^ val ^ res8) & 0x10)) f |= Z80_FLAG_H;
    if (((c->a ^ ~val) & (c->a ^ res8) & 0x80)) f |= Z80_FLAG_PV;
    c->a = res8;
    c->f = f;
}

static inline void alu_sub(z80_t *c, uint8_t val, uint8_t carry) {
    uint16_t res = c->a - val - carry;
    uint8_t res8 = (uint8_t)res;
    uint8_t f = Z80_FLAG_N | (res8 & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X));
    if (res8 == 0) f |= Z80_FLAG_Z;
    if (res & 0x100) f |= Z80_FLAG_C;
    if (((c->a ^ val ^ res8) & 0x10)) f |= Z80_FLAG_H;
    if (((c->a ^ val) & (c->a ^ res8) & 0x80)) f |= Z80_FLAG_PV;
    c->a = res8;
    c->f = f;
}

static inline void alu_cp(z80_t *c, uint8_t val) {
    uint16_t res = c->a - val;
    uint8_t res8 = (uint8_t)res;
    uint8_t f = Z80_FLAG_N | (res8 & Z80_FLAG_S) | (val & (Z80_FLAG_Y | Z80_FLAG_X));
    if (res8 == 0) f |= Z80_FLAG_Z;
    if (res & 0x100) f |= Z80_FLAG_C;
    if (((c->a ^ val ^ res8) & 0x10)) f |= Z80_FLAG_H;
    if (((c->a ^ val) & (c->a ^ res8) & 0x80)) f |= Z80_FLAG_PV;
    c->f = f;
}

static inline void alu_and(z80_t *c, uint8_t val) {
    c->a &= val;
    c->f = sz53p_table[c->a] | Z80_FLAG_H;
}

static inline void alu_or(z80_t *c, uint8_t val) {
    c->a |= val;
    c->f = sz53p_table[c->a];
}

static inline void alu_xor(z80_t *c, uint8_t val) {
    c->a ^= val;
    c->f = sz53p_table[c->a];
}

static inline uint8_t alu_inc(z80_t *c, uint8_t val) {
    uint8_t res = val + 1;
    uint8_t f = (c->f & Z80_FLAG_C) | (res & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X));
    if (res == 0) f |= Z80_FLAG_Z;
    if ((val & 0x0F) == 0x0F) f |= Z80_FLAG_H;
    if (val == 0x7F) f |= Z80_FLAG_PV;
    c->f = f;
    return res;
}

static inline uint8_t alu_dec(z80_t *c, uint8_t val) {
    uint8_t res = val - 1;
    uint8_t f = (c->f & Z80_FLAG_C) | Z80_FLAG_N | (res & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X));
    if (res == 0) f |= Z80_FLAG_Z;
    if ((val & 0x0F) == 0x00) f |= Z80_FLAG_H;
    if (val == 0x80) f |= Z80_FLAG_PV;
    c->f = f;
    return res;
}

static inline void alu_dispatch(z80_t *c, uint8_t op, uint8_t val) {
    switch (op) {
        case 0: alu_add(c, val, 0); break;
        case 1: alu_add(c, val, c->f & Z80_FLAG_C); break;
        case 2: alu_sub(c, val, 0); break;
        case 3: alu_sub(c, val, c->f & Z80_FLAG_C); break;
        case 4: alu_and(c, val); break;
        case 5: alu_xor(c, val); break;
        case 6: alu_or(c, val); break;
        case 7: alu_cp(c, val); break;
    }
}

static inline uint16_t alu_add16(z80_t *c, uint16_t a, uint16_t b) {
    uint32_t res = (uint32_t)a + b;
    c->wz = a + 1;
    uint8_t f = c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV);
    f |= ((res >> 8) & (Z80_FLAG_Y | Z80_FLAG_X));
    if (res & 0x10000) f |= Z80_FLAG_C;
    if (((a ^ b ^ res) & 0x1000)) f |= Z80_FLAG_H;
    c->f = f;
    return (uint16_t)res;
}

static inline uint16_t alu_adc16(z80_t *c, uint16_t a, uint16_t b) {
    uint8_t cy = c->f & Z80_FLAG_C;
    uint32_t res = (uint32_t)a + b + cy;
    uint16_t res16 = (uint16_t)res;
    c->wz = a + 1;
    uint8_t f = (res16 >> 8) & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X);
    if (res16 == 0) f |= Z80_FLAG_Z;
    if (res & 0x10000) f |= Z80_FLAG_C;
    if (((a ^ b ^ res16) & 0x1000)) f |= Z80_FLAG_H;
    if (((a ^ ~b) & (a ^ res16) & 0x8000)) f |= Z80_FLAG_PV;
    c->f = f;
    return res16;
}

static inline uint16_t alu_sbc16(z80_t *c, uint16_t a, uint16_t b) {
    uint8_t cy = c->f & Z80_FLAG_C;
    uint32_t res = (uint32_t)a - b - cy;
    uint16_t res16 = (uint16_t)res;
    c->wz = a + 1;
    uint8_t f = Z80_FLAG_N | ((res16 >> 8) & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X));
    if (res16 == 0) f |= Z80_FLAG_Z;
    if (res & 0x10000) f |= Z80_FLAG_C;
    if (((a ^ b ^ res16) & 0x1000)) f |= Z80_FLAG_H;
    if (((a ^ b) & (a ^ res16) & 0x8000)) f |= Z80_FLAG_PV;
    c->f = f;
    return res16;
}

static inline bool check_cond(z80_t *c, uint8_t cc) {
    switch (cc) {
        case 0: return !(c->f & Z80_FLAG_Z);  /* NZ */
        case 1: return  (c->f & Z80_FLAG_Z);  /* Z */
        case 2: return !(c->f & Z80_FLAG_C);  /* NC */
        case 3: return  (c->f & Z80_FLAG_C);  /* C */
        case 4: return !(c->f & Z80_FLAG_PV); /* PO */
        case 5: return  (c->f & Z80_FLAG_PV); /* PE */
        case 6: return !(c->f & Z80_FLAG_S);  /* P */
        case 7: return  (c->f & Z80_FLAG_S);  /* M */
    }
    return false;
}

/* CB Prefix Bit/Shift Operations */
static uint8_t exec_cb_op(z80_t *c, uint8_t op, uint8_t val) {
    uint8_t y = (op >> 3) & 7;
    uint8_t x = (op >> 6) & 3;
    if (x == 0) {
        uint8_t cy = 0;
        switch (y) {
            case 0: cy = (val >> 7); val = (val << 1) | cy; break;                  /* RLC */
            case 1: cy = (val & 1);  val = (val >> 1) | (cy << 7); break;           /* RRC */
            case 2: cy = (val >> 7); val = (val << 1) | (c->f & Z80_FLAG_C); break; /* RL */
            case 3: cy = (val & 1);  val = (val >> 1) | ((c->f & Z80_FLAG_C) << 7); break; /* RR */
            case 4: cy = (val >> 7); val = (val << 1); break;                       /* SLA */
            case 5: cy = (val & 1);  val = (val >> 1) | (val & 0x80); break;        /* SRA */
            case 6: cy = (val >> 7); val = (val << 1) | 1; break;                   /* SLL (Undoc) */
            case 7: cy = (val & 1);  val = (val >> 1); break;                       /* SRL */
        }
        c->f = sz53p_table[val] | cy;
        return val;
    } else if (x == 1) { /* BIT y, val */
        uint8_t res = val & (1 << y);
        uint8_t f = (c->f & Z80_FLAG_C) | Z80_FLAG_H | (val & (Z80_FLAG_Y | Z80_FLAG_X));
        if (res == 0) f |= (Z80_FLAG_Z | Z80_FLAG_PV);
        if (y == 7 && res) f |= Z80_FLAG_S;
        c->f = f;
        return val;
    } else if (x == 2) { /* RES y, val */
        return val & ~(1 << y);
    } else {             /* SET y, val */
        return val | (1 << y);
    }
}

/* Register Accessor Helpers supporting IX/IY substitution */
static uint8_t get_r8(z80_t *c, uint8_t idx, uint16_t *hl_ptr, int8_t disp, bool has_disp) {
    switch (idx) {
        case 0: return c->b;
        case 1: return c->c;
        case 2: return c->d;
        case 3: return c->e;
        case 4: return has_disp ? c->h : (uint8_t)(*hl_ptr >> 8);
        case 5: return has_disp ? c->l : (uint8_t)(*hl_ptr & 0xFF);
        case 6: {
            uint16_t addr = has_disp ? (uint16_t)(*hl_ptr + disp) : *hl_ptr;
            if (has_disp) c->wz = addr;
            return rb(c, addr);
        }
        case 7: return c->a;
    }
    return 0;
}

static void set_r8(z80_t *c, uint8_t idx, uint8_t val, uint16_t *hl_ptr, int8_t disp, bool has_disp) {
    switch (idx) {
        case 0: c->b = val; break;
        case 1: c->c = val; break;
        case 2: c->d = val; break;
        case 3: c->e = val; break;
        case 4:
            if (has_disp) c->h = val;
            else *hl_ptr = (*hl_ptr & 0x00FF) | ((uint16_t)val << 8);
            break;
        case 5:
            if (has_disp) c->l = val;
            else *hl_ptr = (*hl_ptr & 0xFF00) | val;
            break;
        case 6: {
            uint16_t addr = has_disp ? (uint16_t)(*hl_ptr + disp) : *hl_ptr;
            if (has_disp) c->wz = addr;
            wb(c, addr, val);
            break;
        }
        case 7: c->a = val; break;
    }
}

static uint16_t get_rp(z80_t *c, uint8_t p, uint16_t *hl_ptr) {
    switch (p) {
        case 0: return c->bc;
        case 1: return c->de;
        case 2: return *hl_ptr;
        case 3: return c->sp;
    }
    return 0;
}

static void set_rp(z80_t *c, uint8_t p, uint16_t val, uint16_t *hl_ptr) {
    switch (p) {
        case 0: c->bc = val; break;
        case 1: c->de = val; break;
        case 2: *hl_ptr = val; break;
        case 3: c->sp = val; break;
    }
}

static uint16_t get_rp2(z80_t *c, uint8_t p, uint16_t *hl_ptr) {
    switch (p) {
        case 0: return c->bc;
        case 1: return c->de;
        case 2: return *hl_ptr;
        case 3: return c->af;
    }
    return 0;
}

static void set_rp2(z80_t *c, uint8_t p, uint16_t val, uint16_t *hl_ptr) {
    switch (p) {
        case 0: c->bc = val; break;
        case 1: c->de = val; break;
        case 2: *hl_ptr = val; break;
        case 3: c->af = val; break;
    }
}

/* ED Prefix Execution */
static uint32_t exec_ed(z80_t *c) {
    inc_r(c);
    uint8_t op = fetch8(c);
    uint8_t x = (op >> 6) & 3;
    uint8_t y = (op >> 3) & 7;
    uint8_t z = op & 7;
    uint8_t p = y >> 1;
    uint8_t q = y & 1;

    if (x == 1) {
        switch (z) {
            case 0: { /* IN r[y], (C) */
                uint8_t val = c->io_read ? c->io_read(c->userdata, c->bc) : 0xFF;
                c->wz = c->bc + 1;
                if (y != 6) set_r8(c, y, val, &c->hl, 0, false);
                c->f = (c->f & Z80_FLAG_C) | sz53p_table[val];
                return 12;
            }
            case 1: { /* OUT (C), r[y] */
                uint8_t val = (y == 6) ? 0 : get_r8(c, y, &c->hl, 0, false);
                if (c->io_write) c->io_write(c->userdata, c->bc, val);
                c->wz = c->bc + 1;
                return 12;
            }
            case 2: { /* SBC HL, rp[p] / ADC HL, rp[p] */
                uint16_t val = get_rp(c, p, &c->hl);
                c->hl = q ? alu_adc16(c, c->hl, val) : alu_sbc16(c, c->hl, val);
                return 15;
            }
            case 3: { /* LD (nn), rp[p] / LD rp[p], (nn) */
                uint16_t addr = fetch16(c);
                c->wz = addr + 1;
                if (q) set_rp(c, p, rw(c, addr), &c->hl);
                else ww(c, addr, get_rp(c, p, &c->hl));
                return 20;
            }
            case 4: { /* NEG */
                uint8_t old_a = c->a;
                c->a = 0;
                alu_sub(c, old_a, 0);
                return 8;
            }
            case 5: { /* RETN / RETI */
                c->iff1 = c->iff2;
                c->pc = pop16(c);
                c->wz = c->pc;
                return 14;
            }
            case 6: { /* IM 0/1/2 */
                static const uint8_t im_map[8] = {0, 0, 1, 2, 0, 0, 1, 2};
                c->im = im_map[y];
                return 8;
            }
            case 7: { /* Special LD & Rotates */
                switch (y) {
                    case 0: c->i = c->a; return 9; /* LD I, A */
                    case 1: c->r = c->a; return 9; /* LD R, A */
                    case 2: /* LD A, I */
                        c->a = c->i;
                        c->f = (c->f & Z80_FLAG_C) | (c->a & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X)) |
                               (c->a == 0 ? Z80_FLAG_Z : 0) | (c->iff2 ? Z80_FLAG_PV : 0);
                        return 9;
                    case 3: /* LD A, R */
                        c->a = c->r;
                        c->f = (c->f & Z80_FLAG_C) | (c->a & (Z80_FLAG_S | Z80_FLAG_Y | Z80_FLAG_X)) |
                               (c->a == 0 ? Z80_FLAG_Z : 0) | (c->iff2 ? Z80_FLAG_PV : 0);
                        return 9;
                    case 4: { /* RRD */
                        uint8_t m = rb(c, c->hl);
                        wb(c, c->hl, (m >> 4) | (c->a << 4));
                        c->a = (c->a & 0xF0) | (m & 0x0F);
                        c->f = (c->f & Z80_FLAG_C) | sz53p_table[c->a];
                        c->wz = c->hl + 1;
                        return 18;
                    }
                    case 5: { /* RLD */
                        uint8_t m = rb(c, c->hl);
                        wb(c, c->hl, (m << 4) | (c->a & 0x0F));
                        c->a = (c->a & 0xF0) | (m >> 4);
                        c->f = (c->f & Z80_FLAG_C) | sz53p_table[c->a];
                        c->wz = c->hl + 1;
                        return 18;
                    }
                    default: return 8; /* NOP */
                }
            }
        }
    } else if (x == 2 && y >= 4 && z <= 3) {
        /* Block Transfer / Search / I/O Instructions */
        int step = (y & 1) ? -1 : 1;
        bool repeat = (y >= 6);

        if (z == 0) { /* LDI, LDD, LDIR, LDDR */
            uint8_t val = rb(c, c->hl);
            wb(c, c->de, val);
            c->hl += step;
            c->de += step;
            c->bc--;
            uint8_t n = val + c->a;
            uint8_t f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_C)) |
                        (n & Z80_FLAG_X) | ((n & 0x02) ? Z80_FLAG_Y : 0) |
                        (c->bc != 0 ? Z80_FLAG_PV : 0);
            c->f = f;
            if (repeat && c->bc != 0) {
                c->pc -= 2;
                c->wz = c->pc + 1;
                return 21;
            }
            return 16;
        } else if (z == 1) { /* CPI, CPD, CPIR, CPDR */
            uint8_t val = rb(c, c->hl);
            uint8_t res = c->a - val;
            c->hl += step;
            c->bc--;
            uint8_t hf = ((c->a ^ val ^ res) & 0x10) ? Z80_FLAG_H : 0;
            uint8_t n = res - (hf ? 1 : 0);
            uint8_t f = (c->f & Z80_FLAG_C) | Z80_FLAG_N | hf |
                        (res & Z80_FLAG_S) | (res == 0 ? Z80_FLAG_Z : 0) |
                        (n & Z80_FLAG_X) | ((n & 0x02) ? Z80_FLAG_Y : 0) |
                        (c->bc != 0 ? Z80_FLAG_PV : 0);
            c->f = f;
            c->wz += step;
            if (repeat && c->bc != 0 && res != 0) {
                c->pc -= 2;
                c->wz = c->pc + 1;
                return 21;
            }
            return 16;
        } else if (z == 2) { /* INI, IND, INIR, INDR */
            uint8_t val = c->io_read ? c->io_read(c->userdata, c->bc) : 0xFF;
            c->wz = c->bc + step;
            wb(c, c->hl, val);
            c->b--;
            c->hl += step;
            uint8_t f = sz53p_table[c->b] & ~Z80_FLAG_PV;
            if (val & 0x80) f |= Z80_FLAG_N;
            uint16_t k = (uint16_t)val + ((c->c + step) & 0xFF);
            if (k > 255) f |= (Z80_FLAG_C | Z80_FLAG_H);
            if ((sz53p_table[(k & 7) ^ c->b] & Z80_FLAG_PV)) f |= Z80_FLAG_PV;
            c->f = f;
            if (repeat && c->b != 0) {
                c->pc -= 2;
                return 21;
            }
            return 16;
        } else if (z == 3) { /* OUTI, OUTD, OTIR, OTDR */
            uint8_t val = rb(c, c->hl);
            c->b--;
            c->wz = c->bc + step;
            if (c->io_write) c->io_write(c->userdata, c->bc, val);
            c->hl += step;
            uint8_t f = sz53p_table[c->b] & ~Z80_FLAG_PV;
            if (val & 0x80) f |= Z80_FLAG_N;
            uint16_t k = (uint16_t)val + c->l;
            if (k > 255) f |= (Z80_FLAG_C | Z80_FLAG_H);
            if ((sz53p_table[(k & 7) ^ c->b] & Z80_FLAG_PV)) f |= Z80_FLAG_PV;
            c->f = f;
            if (repeat && c->b != 0) {
                c->pc -= 2;
                return 21;
            }
            return 16;
        }
    }
    return 8; /* Undefined ED opcodes act as 2-byte NOPs */
}

void z80_init(z80_t *cpu) {
    init_tables();
    memset(cpu, 0, sizeof(z80_t));
    z80_reset(cpu);
}

void z80_reset(z80_t *cpu) {
    cpu->af = cpu->bc = cpu->de = cpu->hl = 0xFFFF;
    cpu->af_ = cpu->bc_ = cpu->de_ = cpu->hl_ = 0xFFFF;
    cpu->ix = cpu->iy = 0xFFFF;
    cpu->sp = 0xFFFF;
    cpu->pc = 0x0000;
    cpu->wz = 0x0000;
    cpu->i = 0x00;
    cpu->r = 0x00;
    cpu->im = 0;
    cpu->iff1 = false;
    cpu->iff2 = false;
    cpu->halted = false;
    cpu->ei_delay = false;
    cpu->int_line = false;
    cpu->nmi_line = false;
    cpu->nmi_pending = false;
}

void z80_set_int(z80_t *cpu, bool active, uint8_t data_bus) {
    cpu->int_line = active;
    cpu->int_data = data_bus;
}

void z80_trigger_nmi(z80_t *cpu) {
    cpu->nmi_pending = true;
}

uint32_t z80_step(z80_t *c) {
    /* 1. Handle Non-Maskable Interrupt (NMI) */
    if (c->nmi_pending) {
        c->nmi_pending = false;
        c->halted = false;
        c->iff2 = c->iff1;
        c->iff1 = false;
        inc_r(c);
        push16(c, c->pc);
        c->pc = 0x0066;
        c->wz = c->pc;
        c->cycles += 11;
        return 11;
    }

    /* 2. Handle Maskable Interrupt (INT) */
    if (c->int_line && c->iff1 && !c->ei_delay) {
        c->halted = false;
        c->iff1 = false;
        c->iff2 = false;
        inc_r(c);
        if (c->im == 0) {
            uint8_t op = c->int_data;
            if ((op & 0xC7) == 0xC7) {
                push16(c, c->pc);
                c->pc = op & 0x38;
                c->wz = c->pc;
            }
            c->cycles += 13;
            return 13;
        } else if (c->im == 1) {
            push16(c, c->pc);
            c->pc = 0x0038;
            c->wz = c->pc;
            c->cycles += 13;
            return 13;
        } else { /* IM 2 */
            push16(c, c->pc);
            uint16_t vec = ((uint16_t)c->i << 8) | (c->int_data & 0xFE);
            c->pc = rw(c, vec);
            c->wz = c->pc;
            c->cycles += 19;
            return 19;
        }
    }

    c->ei_delay = false;

    /* 3. HALT State executes internal NOPs until interrupted */
    if (c->halted) {
        inc_r(c);
        c->cycles += 4;
        return 4;
    }

    /* 4. Fetch Opcode and Handle Index Prefixes (DD / FD) */
    uint16_t *hl_ptr = &c->hl;
    uint32_t prefix_cycles = 0;
    uint8_t op;

    while (true) {
        inc_r(c);
        op = fetch8(c);
        if (op == 0xDD) {
            hl_ptr = &c->ix;
            prefix_cycles += 4;
        } else if (op == 0xFD) {
            hl_ptr = &c->iy;
            prefix_cycles += 4;
        } else {
            break;
        }
    }

    bool is_indexed = (hl_ptr != &c->hl);
    uint32_t t = prefix_cycles;

    /* 5. Handle CB Prefix (including DDCB / FDCB) */
    if (op == 0xCB) {
        if (is_indexed) {
            int8_t disp = (int8_t)fetch8(c);
            uint8_t cb_op = fetch8(c);
            uint16_t addr = *hl_ptr + disp;
            c->wz = addr;
            uint8_t val = rb(c, addr);
            uint8_t res = exec_cb_op(c, cb_op, val);
            uint8_t x = (cb_op >> 6) & 3;
            uint8_t z = cb_op & 7;
            if (x != 1) {
                wb(c, addr, res);
                if (z != 6) set_r8(c, z, res, &c->hl, 0, false);
                t += 19;
            } else {
                t += 16;
            }
        } else {
            inc_r(c);
            uint8_t cb_op = fetch8(c);
            uint8_t z = cb_op & 7;
            uint8_t val = get_r8(c, z, &c->hl, 0, false);
            uint8_t res = exec_cb_op(c, cb_op, val);
            uint8_t x = (cb_op >> 6) & 3;
            if (x != 1) {
                set_r8(c, z, res, &c->hl, 0, false);
                t += (z == 6) ? 15 : 8;
            } else {
                t += (z == 6) ? 12 : 8;
            }
        }
        c->cycles += t;
        return t;
    }

    /* 6. Handle ED Prefix */
    if (op == 0xED) {
        t += exec_ed(c);
        c->cycles += t;
        return t;
    }

    /* 7. Main Instruction Matrix */
    uint8_t x = (op >> 6) & 3;
    uint8_t y = (op >> 3) & 7;
    uint8_t z = op & 7;
    uint8_t p = y >> 1;
    uint8_t q = y & 1;

    if (x == 0) {
        switch (z) {
            case 0: {
                switch (y) {
                    case 0: t += 4; break;
                    case 1: { uint16_t tmp = c->af; c->af = c->af_; c->af_ = tmp; t += 4; break; }
                    case 2: {
                        int8_t d = (int8_t)fetch8(c);
                        if (--c->b != 0) { c->pc += d; c->wz = c->pc; t += 13; } else { t += 8; }
                        break;
                    }
                    case 3: { int8_t d = (int8_t)fetch8(c); c->pc += d; c->wz = c->pc; t += 12; break; }
                    default: {
                        int8_t d = (int8_t)fetch8(c);
                        if (check_cond(c, y - 4)) { c->pc += d; c->wz = c->pc; t += 12; } else { t += 7; }
                        break;
                    }
                }
                break;
            }
            case 1: {
                if (q == 0) { set_rp(c, p, fetch16(c), hl_ptr); t += 10; }
                else { *hl_ptr = alu_add16(c, *hl_ptr, get_rp(c, p, hl_ptr)); t += 11; }
                break;
            }
            case 2: {
                switch (y) {
                    case 0: wb(c, c->bc, c->a); c->wz = ((uint16_t)c->a << 8) | ((c->bc + 1) & 0xFF); t += 7; break;
                    case 1: c->a = rb(c, c->bc); c->wz = c->bc + 1; t += 7; break;
                    case 2: wb(c, c->de, c->a); c->wz = ((uint16_t)c->a << 8) | ((c->de + 1) & 0xFF); t += 7; break;
                    case 3: c->a = rb(c, c->de); c->wz = c->de + 1; t += 7; break;
                    case 4: { uint16_t nn = fetch16(c); ww(c, nn, *hl_ptr); c->wz = nn + 1; t += 16; break; }
                    case 5: { uint16_t nn = fetch16(c); *hl_ptr = rw(c, nn); c->wz = nn + 1; t += 16; break; }
                    case 6: { uint16_t nn = fetch16(c); wb(c, nn, c->a); c->wz = ((uint16_t)c->a << 8) | ((nn + 1) & 0xFF); t += 13; break; }
                    case 7: { uint16_t nn = fetch16(c); c->a = rb(c, nn); c->wz = nn + 1; t += 13; break; }
                }
                break;
            }
            case 3: {
                uint16_t val = get_rp(c, p, hl_ptr);
                set_rp(c, p, q ? (val - 1) : (val + 1), hl_ptr);
                t += 6;
                break;
            }
            case 4: {
                bool disp_needed = (is_indexed && y == 6);
                int8_t d = disp_needed ? (int8_t)fetch8(c) : 0;
                uint8_t val = get_r8(c, y, hl_ptr, d, disp_needed);
                set_r8(c, y, alu_inc(c, val), hl_ptr, d, disp_needed);
                t += (y == 6) ? (disp_needed ? 19 : 11) : 4;
                break;
            }
            case 5: {
                bool disp_needed = (is_indexed && y == 6);
                int8_t d = disp_needed ? (int8_t)fetch8(c) : 0;
                uint8_t val = get_r8(c, y, hl_ptr, d, disp_needed);
                set_r8(c, y, alu_dec(c, val), hl_ptr, d, disp_needed);
                t += (y == 6) ? (disp_needed ? 19 : 11) : 4;
                break;
            }
            case 6: {
                bool disp_needed = (is_indexed && y == 6);
                int8_t d = disp_needed ? (int8_t)fetch8(c) : 0;
                uint8_t n = fetch8(c);
                set_r8(c, y, n, hl_ptr, d, disp_needed);
                t += (y == 6) ? (disp_needed ? 15 : 10) : 7;
                break;
            }
            case 7: {
                switch (y) {
                    case 0: { uint8_t cy = c->a >> 7; c->a = (c->a << 1) | cy; c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV)) | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)) | cy; break; }
                    case 1: { uint8_t cy = c->a & 1; c->a = (c->a >> 1) | (cy << 7); c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV)) | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)) | cy; break; }
                    case 2: { uint8_t cy = c->a >> 7; c->a = (c->a << 1) | (c->f & Z80_FLAG_C); c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV)) | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)) | cy; break; }
                    case 3: { uint8_t cy = c->a & 1; c->a = (c->a >> 1) | ((c->f & Z80_FLAG_C) << 7); c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV)) | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)) | cy; break; }
                    case 4: {
                        uint8_t corr = 0; uint8_t cy = c->f & Z80_FLAG_C;
                        if ((c->f & Z80_FLAG_H) || (c->a & 0x0F) > 9) corr |= 0x06;
                        if (cy || c->a > 0x99) { corr |= 0x60; cy = Z80_FLAG_C; }
                        uint8_t old_a = c->a;
                        if (c->f & Z80_FLAG_N) c->a -= corr; else c->a += corr;
                        uint8_t hf = ((old_a ^ c->a) & 0x10) ? Z80_FLAG_H : 0;
                        c->f = (c->f & Z80_FLAG_N) | sz53p_table[c->a] | cy | hf;
                        break;
                    }
                    case 5: { c->a = ~c->a; c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV | Z80_FLAG_C)) | Z80_FLAG_H | Z80_FLAG_N | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)); break; }
                    case 6: { c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV)) | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)) | Z80_FLAG_C; break; }
                    case 7: { uint8_t cy = c->f & Z80_FLAG_C; c->f = (c->f & (Z80_FLAG_S | Z80_FLAG_Z | Z80_FLAG_PV)) | (c->a & (Z80_FLAG_Y | Z80_FLAG_X)) | (cy ? Z80_FLAG_H : Z80_FLAG_C); break; }
                }
                t += 4;
                break;
            }
        }
    } else if (x == 1) {
        if (y == 6 && z == 6) { c->halted = true; t += 4; }
        else {
            bool disp_needed = (is_indexed && (y == 6 || z == 6));
            int8_t d = disp_needed ? (int8_t)fetch8(c) : 0;
            uint8_t val = get_r8(c, z, hl_ptr, d, disp_needed);
            set_r8(c, y, val, hl_ptr, d, disp_needed);
            t += (y == 6 || z == 6) ? (disp_needed ? 15 : 7) : 4;
        }
    } else if (x == 2) {
        bool disp_needed = (is_indexed && z == 6);
        int8_t d = disp_needed ? (int8_t)fetch8(c) : 0;
        uint8_t val = get_r8(c, z, hl_ptr, d, disp_needed);
        alu_dispatch(c, y, val);
        t += (z == 6) ? (disp_needed ? 15 : 7) : 4;
    } else {
        switch (z) {
            case 0: { if (check_cond(c, y)) { c->pc = pop16(c); c->wz = c->pc; t += 11; } else { t += 5; } break; }
            case 1: {
                if (q == 0) { set_rp2(c, p, pop16(c), hl_ptr); t += 10; }
                else {
                    switch (p) {
                        case 0: c->pc = pop16(c); c->wz = c->pc; t += 10; break;
                        case 1: { uint16_t tmp; tmp = c->bc; c->bc = c->bc_; c->bc_ = tmp; tmp = c->de; c->de = c->de_; c->de_ = tmp; tmp = c->hl; c->hl = c->hl_; c->hl_ = tmp; t += 4; break; }
                        case 2: c->pc = *hl_ptr; t += 4; break;
                        case 3: c->sp = *hl_ptr; t += 6; break;
                    }
                }
                break;
            }
            case 2: { uint16_t nn = fetch16(c); c->wz = nn; if (check_cond(c, y)) c->pc = nn; t += 10; break; }
            case 3: {
                switch (y) {
                    case 0: c->pc = fetch16(c); c->wz = c->pc; t += 10; break;
                    case 2: { uint8_t n = fetch8(c); uint16_t port = ((uint16_t)c->a << 8) | n; if (c->io_write) c->io_write(c->userdata, port, c->a); c->wz = ((uint16_t)c->a << 8) | ((n + 1) & 0xFF); t += 11; break; }
                    case 3: { uint8_t n = fetch8(c); uint16_t port = ((uint16_t)c->a << 8) | n; c->wz = port + 1; c->a = c->io_read ? c->io_read(c->userdata, port) : 0xFF; t += 11; break; }
                    case 4: { uint16_t val = rw(c, c->sp); ww(c, c->sp, *hl_ptr); *hl_ptr = val; c->wz = val; t += 19; break; }
                    case 5: { uint16_t tmp = c->de; c->de = c->hl; c->hl = tmp; t += 4; break; }
                    case 6: c->iff1 = c->iff2 = false; t += 4; break;
                    case 7: c->iff1 = c->iff2 = true; c->ei_delay = true; t += 4; break;
                }
                break;
            }
            case 4: { uint16_t nn = fetch16(c); c->wz = nn; if (check_cond(c, y)) { push16(c, c->pc); c->pc = nn; t += 17; } else { t += 10; } break; }
            case 5: {
                if (q == 0) { push16(c, get_rp2(c, p, hl_ptr)); t += 11; }
                else if (p == 0) { uint16_t nn = fetch16(c); push16(c, c->pc); c->pc = nn; c->wz = nn; t += 17; }
                break;
            }
            case 6: { alu_dispatch(c, y, fetch8(c)); t += 7; break; }
            case 7: { push16(c, c->pc); c->pc = y * 8; c->wz = c->pc; t += 11; break; }
        }
    }

    c->cycles += t;
    return t;
}

uint64_t z80_run(z80_t *cpu, uint64_t target_cycles) {
    uint64_t start = cpu->cycles;
    while ((cpu->cycles - start) < target_cycles) {
        z80_step(cpu);
    }
    return cpu->cycles - start;
}
