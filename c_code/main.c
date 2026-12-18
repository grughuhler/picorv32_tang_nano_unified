/* Copyright 2025 Grug Huhler.  License SPDX BSD-2-Clause.

   This is a test program for the simple SoC based on the PicoRV32 core.
   It can be used on either the Tang Nano 9K or the Tang Nano 20K, but
   only the former contains user flash.
*/

#include "std_int_types.h"
#include "leds.h"
#include "uart.h"
#include "countdown_timer.h"
#include "readtime.h"
#include "sd_card_cgpt.h"
#if defined(BOARD_9K)
#include "uflash.h"
#include "xorshift32.h"
#elif defined(BOARD_20K)
#include "ws2812b.h"
#else
#error "BOARD NOT PROPERLY DEFINED.  Try make clean; make 9k|10k"
#endif

extern uint32_t timer_instr(uint32_t val);   /* from startup.S */
extern uint32_t maskirq_instr(uint32_t val); /* from startup.S */

uint32_t timer_irq_count;
uint32_t illegal_irq_count;
uint32_t buserr_irq_count;
uint32_t irq3_count;

#define MEMSIZE 512
uint32_t mem[MEMSIZE];
uint32_t test_vals[] = {0, 0xffffffff, 0xaaaaaaaa, 0x55555555, 0xdeadbeef};

/* A simple memory test.  Delete this and also array mem
   above to free much of the SRAM for other things
*/

int mem_test (void)
{
  int i, test, errors;
  uint32_t val, val_read;

  errors = 0;
  for (test = 0; test < sizeof(test_vals)/sizeof(test_vals[0]); test++) {

    for (i = 0; i < MEMSIZE; i++) mem[i] = test_vals[test];

    for (i = 0; i < MEMSIZE; i++) {
      val_read = mem[i];
      if (val_read != test_vals[test]) errors += 1;
    }
  }

  for (i = 0; i < MEMSIZE; i++) mem[i] = i + (i << 17);

  for (i = 0; i < MEMSIZE; i++) {
    val_read = mem[i];
    if (val_read != i + (i << 17)) errors += 1;
  }

  return(errors);
}

#define MEMSIZE2 (2*1024*1024)
int mem_test2 (void)
{
  int i, test, errors;
  uint32_t val, val_read;
  volatile uint32_t *buf = (volatile uint32_t *) 0x800000; // 0x800000 is start of sdram

  errors = 0;
  for (test = 0; test < sizeof(test_vals)/sizeof(test_vals[0]); test++) {

    for (i = 0; i < MEMSIZE2; i++) buf[i] = test_vals[test];

    for (i = 0; i < MEMSIZE2; i++) {
      val_read = buf[i];
      if (val_read != test_vals[test]) errors += 1;
    }
  }

  for (i = 0; i < MEMSIZE2; i++) buf[i] = 0xc0000000 + 4*i;

  for (i = 0; i < MEMSIZE2; i++) {
    val_read = buf[i];
    if (val_read != 0xc0000000 + 4*i) errors += 1;
  }

  return(errors);
}

void mem_test_gaps(void)
{
    volatile uint32_t *w = (volatile uint32_t *)0x800000;
    volatile uint16_t *h = (volatile uint16_t *)0x800000;
    volatile uint8_t  *b = (volatile uint8_t  *)0x800000;
    int errors = 0;
    int i, k;

    // 1 & 2a. Cached write-hit + byte/halfword enables (BSRAM hit AND SDRAM write-through)
    w[0] = 0x11223344;
    if (w[0] != 0x11223344) errors++;         // Load line 0 into cache
    b[0] = 0xAA; if (w[0] != 0x112233AA) errors++; // Verify BSRAM byte 0 on read hit
    b[1] = 0xBB; if (w[0] != 0x1122BBAA) errors++; // Byte 1
    b[2] = 0xCC; if (w[0] != 0x11CCBBAA) errors++; // Byte 2
    b[3] = 0xDD; if (w[0] != 0xDDCCBBAA) errors++; // Byte 3
    (void)w[512];                              // Evict line 0 (+0x800 stride)
    if (w[0] != 0xDDCCBBAA) errors++;         // Verify SDRAM got all 4 masked writes

    h[0] = 0x5566; if (w[0] != 0xDDCC5566) errors++; // Halfword 0 hit
    h[1] = 0x7788; if (w[0] != 0x77885566) errors++; // Halfword 1 hit
    (void)w[512];                              // Evict line 0
    if (w[0] != 0x77885566) errors++;         // Verify SDRAM

    // 2b. Uncached byte writes (write miss on line 1 = word 8)
    w[8] = 0x01020304;
    (void)w[520];                              // Ensure line 1 holds different tag
    b[32] = 0xEF;                              // Byte 0 of w[8] (uncached)
    b[34] = 0xBE;                              // Byte 2 of w[8] (uncached)
    if (w[8] != 0x01BE03EF) errors++;         // Verify untouched bytes survived

    // 3. Read-miss refill starting at every offset 0..7
    for (k = 0; k < 8; k++) w[k] = 0xA0000000u + (uint32_t)k;
    for (k = 0; k < 8; k++) {
        (void)w[512];                          // Evict line 0
        if (w[k] != (0xA0000000u + (uint32_t)k)) errors++; // Miss on offset k
        for (i = 0; i < 8; i++) {              // Remaining 7 words as hits
            if (w[i] != (0xA0000000u + (uint32_t)i)) errors++;
        }
    }

    // 4. Simultaneous Switching Noise (all 32 DQ bits flip every clock of every burst)
    for (i = 0; i < 16384; i++) w[i] = (i & 1) ? 0xFFFFFFFFu : 0x00000000u;
    for (i = 0; i < 16384; i++) {
        uint32_t exp = (i & 1) ? 0xFFFFFFFFu : 0x00000000u;
        if (w[i] != exp) errors++;
    }
    for (i = 0; i < 16384; i++) w[i] = (i & 1) ? 0x55555555u : 0xAAAAAAAAu;
    for (i = 0; i < 16384; i++) {
        uint32_t exp = (i & 1) ? 0x55555555u : 0xAAAAAAAAu;
        if (w[i] != exp) errors++;
    }

  if (errors)
    uart_puts(" [FAILED]\r\n");
  else
    uart_puts(" [PASSED]\r\n");
}

static uint32_t stress_prng(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

static uint32_t stress_addr_hash(uint32_t idx)
{
    uint32_t x = idx ^ 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

static void report_mem_err(char *phase, uint32_t byte_addr,
                           uint32_t got, uint32_t exp, int *errors)
{
    if (*errors < 4) {
        uart_puts("\r\n  ERR [");
        uart_puts(phase);
        uart_puts("] @");
        uart_print_hex(byte_addr);
        uart_puts(" got=");
        uart_print_hex(got);
        uart_puts(" exp=");
        uart_print_hex(exp);
        uart_puts(" xor=");
        uart_print_hex(got ^ exp);
    }
    (*errors)++;
}

/* Comprehensive cached-RAM stress suite (runs from BSRAM, reuses mem[512]):
 *   [1/6] 21-bit walking-1 / walking-0 address & CA0/CA1/CA2 boundary check
 *   [2/6] DDR half-cycle ISI (ByteA vs ByteB crosstalk) & high-row byte/half masks
 *   [3/6] 65,536-op randomized rb/rh/rw/wb/wh/ww shadow test vs BSRAM mem[512]
 *         across 4 conflicting tag regions (0x800000, 0x800800, 0xC00000, 0xFFF800)
 *   [4/6] Execute-from-RAM (mem_instr) + self-evicting I/D cache thrash test
 *   [5/6] Full-8MB bijective hash write + 500 ms idle refresh-retention check
 *   [6/6] Full-8MB ascending read/invert March + descending (CWF offset 7->0) verify
 */
void mem_test_stress(void)
{
    volatile uint32_t *w = (volatile uint32_t *)0x800000u;
    volatile uint32_t *mw = (volatile uint32_t *)mem;
    volatile uint16_t *mh = (volatile uint16_t *)mem;
    volatile uint8_t  *mb = (volatile uint8_t  *)mem;
    static const uint32_t bases[4] = {
        0x000000u, 0x1FFFFFu, 0x155555u, 0x0AAAAAu
    };
    static const uint32_t shadow_bases[4] = {
        0x800000u, /* Tag 0x000, lines 0..15 */
        0x800800u, /* Tag 0x001, lines 0..15 */
        0xC00000u, /* Tag 0x800, lines 0..15 (CA0[1]=1) */
        0xFFF800u  /* Tag 0xFFF, lines 0..15 (CA0[1:0]=11) */
    };
    /* Position-independent RV32I loop placed in PSRAM/SDRAM at offset 1 (0x800004),
     * spanning cache line 0 -> line 1 while loading/storing 0x800800+ to evict
     * its own instruction cache line on every iteration:
     *   uint32_t fn(volatile uint32_t *p, uint32_t n, uint32_t acc)
     */
    static const uint32_t ram_fn_code[13] = {
        0x00000013u, /* 0x800004: nop                        */
        0x00000013u, /* 0x800008: loop: nop                  */
        0x00000013u, /* 0x80000c: nop                        */
        0x00000013u, /* 0x800010: nop                        */
        0x00052283u, /* 0x800014: lw   t0, 0(a0)             */
        0x00564633u, /* 0x800018: xor  a2, a2, t0            */
        0x13760613u, /* 0x80001c: addi a2, a2, 0x137 (end L0)*/
        0x00C52023u, /* 0x800020: sw   a2, 0(a0)   (start L1)*/
        0x00450513u, /* 0x800024: addi a0, a0, 4             */
        0xFFF58593u, /* 0x800028: addi a1, a1, -1            */
        0xFC059EE3u, /* 0x80002c: bne  a1, x0, loop (-36)    */
        0x00060513u, /* 0x800030: mv   a0, a2                */
        0x00008067u  /* 0x800034: ret                        */
    };
    int errors = 0;
    int prev_err;
    uint32_t b, bit, i, rng;

    /* [1/6] 21-bit address walking-1 / walking-0 & aliasing check */
    uart_puts("[1/6] Addr walk... ");
    prev_err = errors;
    for (b = 0; b < 4; b++) {
        uint32_t base = bases[b];
        w[base] = 0xA5A50000u ^ base;
        for (bit = 0; bit < 21; bit++) {
            uint32_t idx = base ^ (1u << bit);
            w[idx] = 0x5A5A0000u ^ (bit << 24) ^ idx;
        }
        /* Evict cached lines before verifying */
        for (i = 0; i < 64; i++) {
            (void)w[(base ^ 0x000200u ^ (i << 3)) & 0x1FFFFFu];
        }
        if (w[base] != (0xA5A50000u ^ base)) {
            report_mem_err("ADDR", 0x800000u + (base << 2),
                           w[base], 0xA5A50000u ^ base, &errors);
        }
        for (bit = 0; bit < 21; bit++) {
            uint32_t idx = base ^ (1u << bit);
            uint32_t exp = 0x5A5A0000u ^ (bit << 24) ^ idx;
            uint32_t got = w[idx];
            if (got != exp) {
                report_mem_err("ADDR", 0x800000u + (idx << 2), got, exp, &errors);
            }
        }
    }
    uart_puts((errors == prev_err) ? "OK\r\n" : "\r\n");

    /* [2/6] DDR half-cycle ISI (ByteA vs ByteB) & high-row byte/halfword masks */
    uart_puts("[2/6] DDR ISI & masks... ");
    prev_err = errors;
    for (b = 0; b < 4; b++) {
        uint32_t row_base = (b == 0) ? 0x000000u :
                            (b == 1) ? 0x080000u :
                            (b == 2) ? 0x100000u : 0x1FFE00u;
        for (i = 0; i < 64; i++) {
            uint32_t pat;
            switch (i & 7u) {
                case 0: pat = 0xFF00FF00u; break; /* DQ=1 rising, DQ=0 falling */
                case 1: pat = 0x00FF00FFu; break; /* DQ=0 rising, DQ=1 falling */
                case 2: pat = 0xAA55AA55u; break; /* Alternating spatial+temp  */
                case 3: pat = 0x55AA55AAu; break;
                case 4: pat = (1u << ((i >> 3) + 24)) | (1u << ((i >> 3) + 8)); break;
                case 5: pat = (1u << ((i >> 3) + 16)) | (1u << (i >> 3)); break;
                case 6: pat = ~((1u << ((i >> 3) + 24)) | (1u << ((i >> 3) + 8))); break;
                default: pat = ~((1u << ((i >> 3) + 16)) | (1u << (i >> 3))); break;
            }
            w[row_base + i] = pat;
        }
        /* Evict all 8 lines via +0x800 tag alias, then read at non-zero offsets */
        for (i = 0; i < 64; i += 8) {
            (void)w[(row_base ^ 0x000200u) + i];
        }
        for (i = 0; i < 64; i++) {
            uint32_t k = (i & ~7u) | ((i + 3u) & 7u);
            uint32_t exp;
            uint32_t got = w[row_base + k];
            switch (k & 7u) {
                case 0: exp = 0xFF00FF00u; break;
                case 1: exp = 0x00FF00FFu; break;
                case 2: exp = 0xAA55AA55u; break;
                case 3: exp = 0x55AA55AAu; break;
                case 4: exp = (1u << ((k >> 3) + 24)) | (1u << ((k >> 3) + 8)); break;
                case 5: exp = (1u << ((k >> 3) + 16)) | (1u << (k >> 3)); break;
                case 6: exp = ~((1u << ((k >> 3) + 24)) | (1u << ((k >> 3) + 8))); break;
                default: exp = ~((1u << ((k >> 3) + 16)) | (1u << (k >> 3))); break;
            }
            if (got != exp) {
                report_mem_err("ISI", 0x800000u + ((row_base + k) << 2),
                               got, exp, &errors);
            }
        }
    }
    uart_puts((errors == prev_err) ? "OK\r\n" : "\r\n");

    /* [3/6] 65,536-op randomized differential shadow test against BSRAM mem[512] */
    uart_puts("[3/6] 64K random shadow... ");
    prev_err = errors;
    rng = 0xCAFE1234u;
    for (i = 0; i < 512; i++) {
        uint32_t v = stress_prng(&rng);
        uint32_t p_addr = shadow_bases[(i >> 7) & 3u] + ((i & 127u) << 2);
        mw[i] = v;
        *(volatile uint32_t *)p_addr = v;
    }
    for (i = 0; i < 65536u; i++) {
        uint32_t r      = stress_prng(&rng);
        uint32_t idx    = r & 511u;
        uint32_t op     = (r >> 9) & 7u;
        uint32_t bsel   = (r >> 12) & 3u;
        uint32_t hsel   = (r >> 12) & 1u;
        uint32_t p_addr = shadow_bases[(idx >> 7) & 3u] + ((idx & 127u) << 2);
        uint32_t val    = stress_prng(&rng);

        if (op == 0) {
            mw[idx] = val;
            *(volatile uint32_t *)p_addr = val;
        } else if (op == 1) {
            mh[(idx << 1) | hsel] = (uint16_t)val;
            *(volatile uint16_t *)(p_addr + (hsel << 1)) = (uint16_t)val;
        } else if (op == 2 || op == 3) {
            mb[(idx << 2) | bsel] = (uint8_t)val;
            *(volatile uint8_t *)(p_addr + bsel) = (uint8_t)val;
        } else if (op == 4 || op == 5) {
            uint32_t got = *(volatile uint32_t *)p_addr;
            uint32_t exp = mw[idx];
            if (got != exp) report_mem_err("SHDW-W", p_addr, got, exp, &errors);
        } else if (op == 6) {
            uint32_t got = *(volatile uint16_t *)(p_addr + (hsel << 1));
            uint32_t exp = mh[(idx << 1) | hsel];
            if (got != exp) report_mem_err("SHDW-H", p_addr + (hsel << 1), got, exp, &errors);
        } else {
            uint32_t got = *(volatile uint8_t *)(p_addr + bsel);
            uint32_t exp = mb[(idx << 2) | bsel];
            if (got != exp) report_mem_err("SHDW-B", p_addr + bsel, got, exp, &errors);
        }
    }
    for (i = 0; i < 512; i++) {
        uint32_t p_addr = shadow_bases[(i >> 7) & 3u] + ((i & 127u) << 2);
        uint32_t got    = *(volatile uint32_t *)p_addr;
        uint32_t exp    = mw[i];
        if (got != exp) report_mem_err("SHDW-END", p_addr, got, exp, &errors);
    }
    uart_puts((errors == prev_err) ? "OK\r\n" : "\r\n");

    /* [4/6] Execute-from-RAM (mem_instr) + self-evicting I/D cache thrash */
    uart_puts("[4/6] Exec-from-RAM thrash... ");
    prev_err = errors;
    {
        typedef uint32_t (*ram_fn_t)(volatile uint32_t *, uint32_t, uint32_t);
        volatile uint32_t *thrash_buf = (volatile uint32_t *)0x800800u;
        uint32_t ref_acc = 0x12345678u;
        uint32_t got_acc;

        for (i = 0; i < 13; i++) {
            w[1 + i] = ram_fn_code[i];
        }
        for (i = 0; i < 64; i++) {
            uint32_t init_v = 0xB4000000u ^ (i << 8) ^ i;
            thrash_buf[i] = init_v;
            mw[i]         = init_v;
        }
        /* Evict code lines 0..1 before jumping into 0x800004 (offset 1) */
        (void)w[512];
        (void)w[520];

        got_acc = ((ram_fn_t)0x800004u)(thrash_buf, 64u, ref_acc);

        for (i = 0; i < 64; i++) {
            ref_acc = (ref_acc ^ mw[i]) + 0x137u;
            mw[i]   = ref_acc;
        }
        if (got_acc != ref_acc) {
            report_mem_err("EXEC-RET", 0x800004u, got_acc, ref_acc, &errors);
        }
        for (i = 0; i < 64; i++) {
            uint32_t got = thrash_buf[i];
            if (got != mw[i]) {
                report_mem_err("EXEC-MEM", 0x800800u + (i << 2), got, mw[i], &errors);
            }
        }
    }
    uart_puts((errors == prev_err) ? "OK\r\n" : "\r\n");

    /* [5/6] Full 8 MB bijective hash write + 500 ms refresh-retention pause */
    uart_puts("[5/6] 8MB write + 500ms retention... ");
    prev_err = errors;
    for (i = 0; i < MEMSIZE2; i++) {
        w[i] = stress_addr_hash(i);
    }
    cdt_delay(CLK_FREQ >> 1);
    uart_puts("OK\r\n");

    /* [6/6] Full 8 MB March: ascending verify/invert + descending CWF verify */
    uart_puts("[6/6] 8MB March (asc invert + desc CWF)... ");
    prev_err = errors;
    for (i = 0; i < MEMSIZE2; i++) {
        uint32_t exp = stress_addr_hash(i);
        uint32_t got = w[i];
        if (got != exp) {
            report_mem_err("MARCH-ASC", 0x800000u + (i << 2), got, exp, &errors);
        }
        w[i] = ~exp;
    }
    for (i = MEMSIZE2; i > 0; i--) {
        uint32_t idx = i - 1u;
        uint32_t exp = ~stress_addr_hash(idx);
        uint32_t got = w[idx];
        if (got != exp) {
            report_mem_err("MARCH-DSC", 0x800000u + (idx << 2), got, exp, &errors);
        }
    }
    uart_puts((errors == prev_err) ? "OK\r\n" : "\r\n");

    if (errors) {
        uart_puts("STRESS TEST FAILED, total errors = ");
        uart_print_hex((uint32_t)errors);
        uart_puts("\r\n");
    } else {
        uart_puts("STRESS TEST PASSED.\r\n");
    }
}

/* Pure CPU-register recomputation of word target_idx after stop_step
 * iterations of the 0xCAFE1234u PRNG sequence (uses zero RAM arrays).
 */
static uint32_t recompute_prng_word(uint32_t stop_step, uint32_t target_idx)
{
    uint32_t rng  = 0xCAFE1234u;
    uint32_t word = 0;
    uint32_t i;

    for (i = 0; i < 512u; i++) {
        uint32_t v = stress_prng(&rng);
        if (i == target_idx) word = v;
    }
    for (i = 0; i < stop_step; i++) {
        uint32_t r    = stress_prng(&rng);
        uint32_t idx  = r & 511u;
        uint32_t op   = (r >> 9) & 7u;
        uint32_t bsel = (r >> 12) & 3u;
        uint32_t hsel = (r >> 12) & 1u;
        uint32_t val  = stress_prng(&rng);

        if (idx == target_idx) {
            if (op == 0) {
                word = val;
            } else if (op == 1) {
                uint32_t shift = hsel << 4;
                word = (word & ~(0xFFFFu << shift)) | ((val & 0xFFFFu) << shift);
            } else if (op == 2 || op == 3) {
                uint32_t shift = bsel << 3;
                word = (word & ~(0xFFu << shift)) | ((val & 0xFFu) << shift);
            }
        }
    }
    return word;
}

static void report_bsram_err(char *phase, uint32_t step, uint32_t stop_step,
                             uint32_t idx, uint32_t mem_w, uint32_t ref_w,
                             int *errors)
{
    if (*errors < 64) {
        uint32_t math_w = recompute_prng_word(stop_step, idx);
        uart_puts("\r\n  ERR [");
        uart_puts(phase);
        uart_puts("] step=");
        uart_print_hex(step);
        uart_puts(" idx=");
        uart_print_hex(idx);
        uart_puts(" @");
        uart_print_hex((uint32_t)&mem[idx]);
        uart_puts(" mem=");
        uart_print_hex(mem_w);
        uart_puts(" ref=");
        uart_print_hex(ref_w);
        uart_puts(" math=");
        uart_print_hex(math_w);
    }
    (*errors)++;
}

/* BSRAM-only reproduction of mem_test_stress Part 3 (never touches PSRAM):
 *   - Keeps a second 512-word buffer ref[512] on the stack in BSRAM so we
 *     can run the exact 0xCAFE1234u 64K random rb/rh/rw/wb/wh/ww sequence
 *     comparing .bss mem[512] against stack ref[512].
 *   - On any mismatch, recomputes the true 32-bit word purely in CPU
 *     registers (math=) to prove which BSRAM buffer flipped.
 *   [1/2] Pure BSRAM (all accesses stay inside 0x00000000..0x00007fff).
 *   [2/2] BSRAM + unmapped 0x00400000 bus toggles (exercises sram_sel 1->0->1
 *         and ungated wstrb via default_sel while PSRAM at 0x00800000+ stays
 *         completely unselected/idle).
 */
extern void cache_test(void);
void mem_test_bsram(void)
{
#if 1
  cache_test();
#else
    uint32_t ref[512];
    volatile uint32_t *mw = (volatile uint32_t *)mem;
    volatile uint16_t *mh = (volatile uint16_t *)mem;
    volatile uint8_t  *mb = (volatile uint8_t  *)mem;
    volatile uint32_t *rw = (volatile uint32_t *)ref;
    volatile uint16_t *rh = (volatile uint16_t *)ref;
    volatile uint8_t  *rb = (volatile uint8_t  *)ref;
    int errors = 0;
    int prev_err;
    uint32_t pass, i, rng;

    uart_puts("BSRAM-only shadow test: mem=@");
    uart_print_hex((uint32_t)mem);
    uart_puts(" ref=@");
    uart_print_hex((uint32_t)ref);
    uart_puts("\r\n");

    for (pass = 0; pass < 2u; pass++) {
        if (pass == 0)
            uart_puts("[1/2] Pure BSRAM 64K random shadow... ");
        else {
          uart_puts("[2/2] BSRAM + unmapped 0x400000 toggle (no PSRAM)...\r\n");
          uart_puts("errors so far: ");
          uart_print_hex(errors);
          uart_puts("\r\n");
          errors = 0;
        }

        prev_err = errors;
        rng = 0xCAFE1234u;

        for (i = 0; i < 512u; i++) {
            uint32_t v = stress_prng(&rng);
            rw[i] = v;
            mw[i] = v;
            if (pass == 1u) {
                uint32_t u_addr = 0x00400000u + ((i & 127u) << 2);
                *(volatile uint32_t *)u_addr = v;
            }
        }

        for (i = 0; i < 65536u; i++) {
            uint32_t r      = stress_prng(&rng);
            uint32_t idx    = r & 511u;
            uint32_t op     = (r >> 9) & 7u;
            uint32_t bsel   = (r >> 12) & 3u;
            uint32_t hsel   = (r >> 12) & 1u;
            uint32_t u_addr = 0x00400000u + ((idx & 127u) << 2);
            uint32_t val    = stress_prng(&rng);

            if (op == 0) {
                rw[idx] = val;
                mw[idx] = val;
                if (pass == 1u) *(volatile uint32_t *)u_addr = val;
            } else if (op == 1) {
                rh[(idx << 1) | hsel] = (uint16_t)val;
                mh[(idx << 1) | hsel] = (uint16_t)val;
                if (pass == 1u) *(volatile uint16_t *)(u_addr + (hsel << 1)) = (uint16_t)val;
            } else if (op == 2 || op == 3) {
                rb[(idx << 2) | bsel] = (uint8_t)val;
                mb[(idx << 2) | bsel] = (uint8_t)val;
                if (pass == 1u) *(volatile uint8_t *)(u_addr + bsel) = (uint8_t)val;
            } else if (op == 4 || op == 5) {
                uint32_t got_m, got_r;
                if (pass == 1u) (void)*(volatile uint32_t *)u_addr;
                got_m = mw[idx];
                got_r = rw[idx];
                if (got_m != got_r)
                    report_bsram_err("BSRAM-W", i, i, idx, got_m, got_r, &errors);
            } else if (op == 6) {
                uint32_t got_m, got_r;
                if (pass == 1u) (void)*(volatile uint16_t *)(u_addr + (hsel << 1));
                got_m = mh[(idx << 1) | hsel];
                got_r = rh[(idx << 1) | hsel];
                if (got_m != got_r)
                    report_bsram_err("BSRAM-H", i, i, idx, mw[idx], rw[idx], &errors);
            } else {
                uint32_t got_m, got_r;
                if (pass == 1u) (void)*(volatile uint8_t *)(u_addr + bsel);
                got_m = mb[(idx << 2) | bsel];
                got_r = rb[(idx << 2) | bsel];
                if (got_m != got_r)
                    report_bsram_err("BSRAM-B", i, i, idx, mw[idx], rw[idx], &errors);
            }
        }

        for (i = 0; i < 512u; i++) {
            uint32_t got_m = mw[i];
            uint32_t got_r = rw[i];
            if (got_m != got_r)
                report_bsram_err("BSRAM-END", 65536u, 65536u, i, got_m, got_r, &errors);
        }

        uart_puts((errors == prev_err) ? "OK\r\n" : "\r\n");
    }

    if (errors) {
        uart_puts("BSRAM TEST FAILED, total errors = ");
        uart_print_hex((uint32_t)errors);
        uart_puts("\r\n");
    } else {
        uart_puts("BSRAM TEST PASSED.\r\n");
    }
#endif
}


void endian_test(void)
{
  volatile uint32_t test_loc = 0;
  volatile uint32_t *addr = &test_loc;
  volatile uint8_t *cp0, *cp3;
  char byte0, byte3;
  uint32_t i, ok;

  cp0 = (volatile uint8_t *) addr;
  cp3 = cp0 + 3;
  *addr = 0x44332211;
  byte0 = *cp0;
  byte3 = *cp3;
  *cp3 = 0xab;
  i = *addr;

  ok = (byte0 == 0x11) && (byte3 == 0x44) && (i == 0xab332211);
  uart_puts("\r\nEndian test: at ");
  uart_print_hex((uint32_t) addr);
  uart_puts(", byte0: ");
  uart_print_hex((uint32_t) byte0);
  uart_puts(", byte3: ");
  uart_print_hex((uint32_t) byte3);
  uart_puts(",\r\n     word: ");
  uart_print_hex(i);
  if (ok)
    uart_puts(" [PASSED]\r\n");
  else
    uart_puts(" [FAILED]\r\n");
}


/* la_functions are useful for looking at the bus using a logic
   analyzer.
*/

void la_wtest(void)
{
  uint32_t v;
  volatile uint32_t *ip = (volatile uint32_t *) &v;
  volatile uint16_t *sp = (volatile uint16_t *) &v;
  volatile uint8_t *cp = (volatile uint8_t *) &v;

  *ip = 0x03020100;  // addr 0x00

  *sp = 0x0302;      // addr 0x00
  *(sp+1) = 0x0100;  // addr 0x02

  *cp = 0x03;        // addr 0x00
  *(cp+1) = 0x02;    // addr 0x01
  *(cp+2) = 0x01;    // addr 0x02
  *(cp+3) = 0x00;    // addr 0x03
}


void la_rtest(void)
{
  uint32_t v;
  volatile uint32_t *ip = (volatile uint32_t *) &v;
  volatile uint16_t *sp = (volatile uint16_t *) &v;
  volatile uint8_t *cp = (volatile uint8_t *) &v;

  *ip = 0x03020100;  // addr 0x00

  *ip;     // addr 0x00

  *sp;     // addr 0x00
  *(sp+1); // addr 0x02

  *cp;     // addr 0x00
  *(cp+1); // addr 0x01
  *(cp+2); // addr 0x02
  *(cp+3); // addr 0x03
}


void countdown_timer_test(void)
{
  uint32_t val;
  uint32_t test_errors = 0;
  
  // If register is little-endian, write to 0x80000013 should set
  // the MSB,  Does it?

  cdt_wbyte3(0xff);
  val = cdt_read();
  if ((val == 0xff000000) || (val < 0xfe000000)) test_errors = 1;

  // Write zero to most significant half-word.
  cdt_whalf2(0);
  val = cdt_read();
  if (val > 0xffff) test_errors |= 2;

  uart_puts("Countdown timer test ");
  if (test_errors) {
    uart_puts("FAILED, mask = ");
    uart_print_hex(test_errors);
    uart_puts("\r\n");
  } else {
    uart_puts("PASSED\r\n");
  }
}

void cycle_delay(uint32_t cycles)
{
  uart_puts("delay ");
  uart_print_hex(cycles);
  uart_puts(" cycles\r\n");
  cdt_delay(cycles);
  uart_puts("done\r\n");
}

void read_led(void)
{
  uint8_t v;
  
  v = get_leds();
  uart_puts("LED = ");
  uart_print_hex(v);
  uart_puts("\r\n");
}

void incr_led(void)
{
  uint8_t v;
  
  v = get_leds();
  set_leds(v+1);
}

void set_led(uint32_t value)
{
  set_leds(value);
}

void memory_test(void)
{
  if (mem_test())
    uart_puts("memory test FAILED.\r\n");
  else
    uart_puts("memory test PASSED.\r\n");
}

void memory_test2(void)
{
  if (mem_test2())
    uart_puts("sdram test FAILED.\r\n");
  else
    uart_puts("sdram test PASSED.\r\n");
}

void read_clock(void)
{
  uart_puts("time is ");
  uart_print_hex(readtime());
  uart_puts("\r\n");
}

void read_clock_ll(void)
{
  time_ll_t t;

  t = readtime_ll();
  uart_puts("time is ");
  uart_print_hex(t.s.time_high);
  uart_putchar(':');
  uart_print_hex(t.s.time_low);
  uart_puts("\r\n");
}

#if defined(BOARD_9K)
void erase_all_flash(void)
{
  volatile uint8_t *p = (volatile uint8_t *) 0x20000;
  time_ll_t start, end;
  uint32_t diff;
  int i;

  start = readtime_ll();
  for (i = 0; i < 38; i++) {
    *p = 0;
    p += 2048;
    uart_print_hex(i);
    uart_puts("\r\n");
  }
  end = readtime_ll();

  diff = end.time_val - start.time_val;
  uart_puts("done in ");
  uart_print_hex(diff);
  uart_puts(" cycles\r\n");
}

void write_all_flash(void)
{
  volatile uint32_t *p = (volatile uint32_t *) 0x20000;
  uint32_t state = 1;
  time_ll_t start, end;
  uint32_t diff;
  int i;

  start = readtime_ll();
  for (i = 0; i < 19456; i++) {
    *p++ = xorshift32(&state);
  }
  end = readtime_ll();

  diff = end.time_val - start.time_val;
  uart_puts("done in ");
  uart_print_hex(diff);
  uart_puts(" cycles\r\n");
}

void check_all_flash(void)
{
  volatile uint32_t *p = (volatile uint32_t *) 0x20000;
  uint32_t state = 1;
  int i, j, errors = 0;

  for (i = 0; i < 304; i++) {
    uart_print_hex(0x20000 + (i << 8)); /* 0x20000 + 4*64*i */
    uart_putchar(' ');
    for (j = 0; j < 64; j++) {
      if (*p++ != xorshift32(&state)) {
        errors += 1;
        uart_putchar('x');
      } else {
        uart_putchar('.');
      }
    }
    uart_puts("\r\n");
  }
  
  uart_puts("errors = ");
  uart_print_hex(errors);
  uart_puts("\r\n");
}
#endif

void toggle_spi(void)
{
  sd_spi_use_helper = 1 - sd_spi_use_helper;
  if (sd_spi_use_helper)
    uart_puts("\r\nusing helper\r\n");
  else
    uart_puts("\r\nusing bit-bang\r\n");
}

void sd_card_init(void)
{
  if (sd_init() >= 0)
    uart_puts("\r\nSD init OK\r\n");
  else
    uart_puts("\r\nSD init failed\r\n");
}

void sd_display_block(uint32_t blk)
{
  uint8_t *buf = (uint8_t *) mem;
  int i;

  if (sd_read_block(blk, buf) < 0) {
    uart_puts("\r\nread failed\r\n");
    return;
  }

  for (i = 0; i < 512/4; i++) {
    uart_print_hex(mem[i]);
    if (i % 8 == 7) uart_puts("\r\n");
    else uart_putchar(' ');
  }

}

void sd_set_block(uint32_t blk, uint32_t start_val)
{
  uint8_t *buf = (uint8_t *) mem;
  int i;

  for (i = 0; i < 512/4; i++) {
    mem[i] = start_val++;
  }

  if (sd_write_block(blk, buf) < 0) {
    uart_puts("\r\nwrite failed\r\n");
    return;
  }
}

void help(void)
{
  uart_puts("ct            : test countdown timer\r\n");
  uart_puts("dc cycles     : delay for cycles\r\n");
#if defined(BOARD_9K)
  uart_puts("cf            : check that uflash values match wf\r\n");
  uart_puts("ef addr       : erase page of uflash\r\n");
  uart_puts("af            : erase all uflash\r\n");
  uart_puts("wf            : write all uflash\r\n");
#endif
  uart_puts("et            : endian test\r\n");
  uart_puts("rl            : read LEDs\r\n");
  uart_puts("il            : increment LEDs\r\n");
  uart_puts("sl value      : set LEDs to value\r\n");
  uart_puts("mt            : memory test\r\n");
  uart_puts("m2            : 8MB pattern memory test\r\n");
  uart_puts("m3            : cache gaps & strobe test\r\n");
  uart_puts("m4            : full 8MB stress, thrash & retention test\r\n");
  uart_puts("m5            : BSRAM-only 64K random shadow test (no PSRAM)\r\n");
  uart_puts("rc            : read clock low\r\n");
  uart_puts("rd            : read clock hi:low\r\n");
  uart_puts("he            : print help\r\n");
  uart_puts("si            : soft reset SD card-- do first\r\n");
  uart_puts("sr            : read specified block from SD\r\n");
  uart_puts("sw            : write specified block of SD\r\n");
  uart_puts("sx            : Toggle using SD SPI helper\r\n");
  uart_puts("bi            : cause bus error\r\n");
  uart_puts("ii            : cause illegal instruction\r\n");
  uart_puts("mi            : set IRQ mask\r\n");
  uart_puts("pi            : print IRQ count\r\n");
  uart_puts("ti            : set timer to val\r\n");
#if defined(BOARD_20K)
  uart_puts("sn            : set ws2812b LED\r\n");
#endif
  uart_puts("rb addr       : read byte\r\n");
  uart_puts("rh addr       : read half word\r\n");
  uart_puts("rw addr       : read word\r\n");
  uart_puts("wb addr value : write byte\r\n");
  uart_puts("wh addr value : write half word\r\n");
  uart_puts("ww addr value : write word\r\n");
  uart_puts("   all numbers are hex\r\n");
}

void read_byte(uint32_t addr)
{
  volatile uint8_t *p = (volatile uint8_t *) addr;

  uart_print_hex(*p);
  uart_puts("\r\n");
}

void read_half(uint32_t addr)
{
  volatile uint16_t *p = (volatile uint16_t *) addr;

  uart_print_hex(*p);
  uart_puts("\r\n");
}

void read_word(uint32_t addr)
{
  uint32_t s_time, e_time, val;
  volatile uint32_t *p = (volatile uint32_t *) addr;

  s_time = readtime();
  val = *p;
  e_time = readtime();

  uart_print_hex(val);
  uart_puts(" : ");
  uart_print_hex(e_time - s_time);
  uart_puts(" clks\r\n");
}

void write_byte(uint32_t addr, uint32_t value)
{
  volatile uint8_t *p = (volatile uint8_t *) addr;

  *p = value;
}

void write_half(uint32_t addr, uint32_t value)
{
  volatile uint16_t *p = (volatile uint16_t *) addr;

  *p = value;
}

void write_word(uint32_t addr, uint32_t value)
{
  uint32_t s_time, e_time, val;
  volatile uint32_t *p = (volatile uint32_t *) addr;

  s_time = readtime();
  *p = value;
  e_time = readtime();

  uart_print_hex(e_time - s_time);
  uart_puts(" clks\r\n");

}

#if defined(BOARD_20K)
void change_ws2812b(uint32_t value)
{
  uart_puts("setting neopixel to ");
  uart_print_hex(value);
  uart_puts("\r\n");
  set_ws2812b(value);
}
#endif

uint32_t *irq(uint32_t *regs, uint32_t irqs)
{
  if ((irqs & 1) != 0) {
    timer_irq_count++;
  }

  if ((irqs & 2) != 0) {
    illegal_irq_count++;
  }

  if ((irqs & 4) != 0) {
    buserr_irq_count++;
  }

  if ((irqs & 8) != 0) {
    irq3_count++;
  }

  return regs;
}

void print_irq_counts(void)
{
  uart_puts("timer: ");
  uart_print_hex(timer_irq_count);
  uart_puts("\r\nillegal: ");
  uart_print_hex(illegal_irq_count);
  uart_puts("\r\nbus error: ");
  uart_print_hex(buserr_irq_count);
  uart_puts("\r\nIRQ3: ");
  uart_print_hex(irq3_count);
  uart_puts("\r\n");
}

void do_timer_instr(uint32_t val)
{
  uint32_t old_val;

  old_val = timer_instr(val);
  uart_puts("old value was ");
  uart_print_hex(old_val);
  uart_puts("\r\n");
}

void do_maskirq_instr(uint32_t val)
{
  uint32_t old_val;

  old_val = maskirq_instr(val);
  uart_puts("old value was ");
  uart_print_hex(old_val);
  uart_puts("\r\n");
}

void illegal(void)
{
  asm volatile ("unimp"); /* Illegal instruction */
}

void buserr(void)
{
  int x, v;
  int *p = &x;

  /* If the compiler detects a misaligned access, it breaks it into a
     sequence of smaller aligned accesses so I use an asm to force a
     misaligned short read */
  asm volatile ("lh %[rd], 1(%[rs])" : [rd] "=r" (v) : [rs] "r" (p));
}


/* struct command lists available commands.  See function help.
 * Each function takes one or two arguments.  The table below
 * contains a pointer to the function to call for each command.
 */

struct command {
  char *cmd_string;
  int num_args;
  union {
    void (*func0)(void);
    void (*func1)(uint32_t val);
    void (*func2)(uint32_t val1, uint32_t val2);
  } u;
} commands[] = {
  {"ct", 0, .u.func0=countdown_timer_test},
  {"dc", 1, .u.func1=cycle_delay}, // cycles
#if defined(BOARD_9K)
  {"ef", 1, .u.func1=erase_page_uflash}, // addr
  {"cf", 0, .u.func0=check_all_flash},
  {"af", 0, .u.func0=erase_all_flash},
  {"wf", 0, .u.func0=write_all_flash},
#endif
  {"et", 0, .u.func0=endian_test},
  {"rl", 0, .u.func0=read_led},
  {"il", 0, .u.func0=incr_led},
  {"sl", 1, .u.func1=set_led},   // val
  {"mt", 0, .u.func0=memory_test},
  {"m2", 0, .u.func0=memory_test2},
  {"m3", 0, .u.func0=mem_test_gaps},
  {"m4", 0, .u.func0=mem_test_stress},
  {"m5", 0, .u.func0=mem_test_bsram},
  {"rc", 0, .u.func0=read_clock},
  {"rd", 0, .u.func0=read_clock_ll},
  {"he", 0, .u.func0=help},
  {"sx", 0, .u.func0=toggle_spi},
  {"si", 0, .u.func0=sd_card_init},
  {"sr", 1, .u.func1=sd_display_block},
  {"sw", 2, .u.func2=sd_set_block},
  {"bi", 0, .u.func0=buserr},
  {"ii", 0, .u.func0=illegal},
  {"mi", 1, .u.func1=do_maskirq_instr},
  {"pi", 0, .u.func0=print_irq_counts},
  {"ti", 1, .u.func1=do_timer_instr},
#if defined(BOARD_20K)
  {"sn", 1, .u.func1=change_ws2812b},
#endif
  {"rb", 1, .u.func1=read_byte}, // addr
  {"rh", 1, .u.func1=read_half}, // addr
  {"rw", 1, .u.func1=read_word}, // addr
  {"wb", 2, .u.func2=write_byte}, // addr, val
  {"wh", 2, .u.func2=write_half}, // addr, val
  {"ww", 2, .u.func2=write_word} // addr, val
};


void eat_spaces(char **buf, uint32_t *len)
{
  while (len > 0) {
    if (**buf == ' ') {
      *buf += 1;
      *len -= 1;
    } else
      break;
  }
}

/* Returns 1 if a number found, else 0.  Number is in *v */

uint32_t get_hex(char **buf, uint32_t *len, uint32_t *v)
{
  int valid = 0;
  int keep_going;
  char ch;

  keep_going = 1;

  *v = 0;
  while (keep_going && (*len > 0)) {

    ch = **buf;
    *buf += 1;
    *len -= 1;

    if ((ch >= '0') && (ch <= '9')) {
      *v = 16*(*v) + (ch - '0');
      valid = 1;
    } else if ((ch >= 'a') && (ch <= 'f')) {
      *v = 16*(*v) + (ch - 'a' + 10);
      valid = 1;
    } else if ((ch >= 'A') && (ch <= 'F')) {
      *v = 16*(*v) + (ch - 'A' + 10);
      valid = 1;
    } else {
      keep_going = 0;
    }
  }

  return valid;
}


void parse(char *buf, uint32_t len)
{
  int i, cmd_not_ok;
  uint32_t val1, val2;

  cmd_not_ok = 1;
  eat_spaces(&buf, &len);
  if (len < 2) goto err;

  for (i = 0; i < sizeof(commands)/sizeof(commands[0]); i++)
    if ((buf[0] == commands[i].cmd_string[0]) && (buf[1] == commands[i].cmd_string[1])) {
      buf += 2;
      len -= 2;
      switch (commands[i].num_args) {
      case 0:
        commands[i].u.func0();
        cmd_not_ok = 0;
        break;
      case 1:
        eat_spaces(&buf, &len);
        if (get_hex(&buf, &len, &val1)) {
          commands[i].u.func1(val1);
          cmd_not_ok = 0;
        }
        break;
      case 2:
        eat_spaces(&buf, &len);
        if (get_hex(&buf, &len, &val1)) {
          eat_spaces(&buf, &len);
          if (get_hex(&buf, &len, &val2)) {
            commands[i].u.func2(val1, val2);
            cmd_not_ok = 0;
          }
        }
        break;
      default:
        break;
      }
      break;
    }

 err:
  if (cmd_not_ok)
    uart_puts("illegal command, he for help\r\n");
}

#define BUFLEN 64

int main()
{
  char buf[BUFLEN];
  uint32_t len;
  
  set_leds(6);

  timer_irq_count = 0;
  illegal_irq_count = 0;
  buserr_irq_count = 0;
  irq3_count = 0;
  
  la_wtest(); /* Could delete these.  They produce transactions that are */
  la_rtest(); /* nice to view on a logic analyzer. */

  uart_set_div(CLK_FREQ/115200.0 + 0.5);
  
  uart_puts("\r\nStarting, CLK_FREQ: 0x");
  uart_print_hex(CLK_FREQ);
  uart_puts("\r\nenter he for a list of commands\r\n");

  while (1) {
    len = uart_gets(buf, BUFLEN);
    if (len != 0) parse(buf, len);
  }

  return 0;
}
