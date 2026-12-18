/* cache_test.S — RV32I (rv32i2p0, ilp32) cache load/store timing test */

    .section .rodata
    .align 2
str_clks:
    .asciz " clks\r\n"
str_err_seq2:
    .asciz "ERROR: Read A0-A3 (seq 2) mismatch\r\n"
str_err_seq4:
    .asciz "ERROR: Read A0-A3 (seq 4) mismatch\r\n"
str_err_seq6:
    .asciz "ERROR: Read A0,B1,A2,B3 (seq 6) mismatch\r\n"
str_err_seq7:
    .asciz "ERROR: Write A0, Read A0 (seq 7) mismatch\r\n"
str_err_seq8:
    .asciz "ERROR: Write A0, Read A1 (seq 8) mismatch\r\n"
seq1:
    .asciz "1: WA0-WA1-WA2-WA3 "
seq2:
    .asciz "2: RA0-RA1-RA2-RA3 "
seq3:
    .asciz "3: WA0-WA1-WA2-WA3 "
seq4:
    .asciz "4: RA0-RA1-RA2-RA3 "
seq5:
    .asciz "5: WA0-WB1-WA2-WB3 "
seq6:
    .asciz "6: RA0-RB1-RA2-RB3 "
seq7:
    .asciz "7: WA0-RA0 "
seq8:
    .asciz "8: WA0-RA1 "

    .section .text
    .align 2
    .globl cache_test
    .type cache_test, @function

/*
 * void cache_test(void);
 *
 * External functions called:
 *   void uart_print_hex(uint32_t val);
 *   void uart_puts(const char *s);
 *
 * Register allocation (all callee-saved registers are preserved):
 *   s0      = Base address A (0x800000: A0=0, A1=4, A2=8, A3=12)
 *   s1      = Base address B (0x900000: B0=0, B1=4, B2=8, B3=12)
 *   s2..s5  = Values read during a timed load sequence
 *   s6..s9  = Test values written (retained as expected values for verification)
 *   t0, t1  = Start and end timestamps from rdtime
 */
cache_test:
    /* Prologue: 48-byte stack frame keeps sp 16-byte aligned (ilp32 ABI) */
    addi    sp, sp, -48
    sw      ra, 44(sp)
    sw      s0, 40(sp)
    sw      s1, 36(sp)
    sw      s2, 32(sp)
    sw      s3, 28(sp)
    sw      s4, 24(sp)
    sw      s5, 20(sp)
    sw      s6, 16(sp)
    sw      s7, 12(sp)
    sw      s8,  8(sp)
    sw      s9,  4(sp)

    /* Initialize base addresses A and B */
    li      s0, 0x800000          /* A0..A3 */
    li      s1, 0x900000          /* B0..B3 */

    /* =====================================================================
     * Sequence 1: Write A0, Write A1, Write A2, Write A3 00000057
     * ===================================================================== */
    la      a0, seq1
    call    uart_puts    
    li      s6, 0x11223344
    li      s7, 0x55667788
    li      s8, 0x99aabbcc
    li      s9, 0xddeeff00

    rdtime  t0
    sw      s6,  0(s0)              /* Write A0 */
    sw      s7,  4(s0)              /* Write A1 */
    sw      s8,  8(s0)              /* Write A2 */
    sw      s9, 12(s0)              /* Write A3 */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* =====================================================================
     * Sequence 2: Read A0, Read A1, Read A2, Read A3 00000045
     * ===================================================================== */
    la      a0, seq2
    call    uart_puts    
    rdtime  t0
    lw      s2,  0(s0)              /* Read A0 */
    lw      s3,  4(s0)              /* Read A1 */
    lw      s4,  8(s0)              /* Read A2 */
    lw      s5, 12(s0)              /* Read A3 */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* Verify Sequence 2 reads against s6..s9 */
    bne     s2, s6, .Lerr_seq2
    bne     s3, s7, .Lerr_seq2
    bne     s4, s8, .Lerr_seq2
    bne     s5, s9, .Lerr_seq2
    j       .Lseq3
.Lerr_seq2:
    la      a0, str_err_seq2
    call    uart_puts

    /* =====================================================================
     * Sequence 3: Write A0, Write A1, Write A2, Write A3 (distinct pattern) 00000057
     * ===================================================================== */
.Lseq3:
    la      a0, seq3
    call    uart_puts    
    li      s6, 0x12345678
    li      s7, 0x9abcdef0
    li      s8, 0x87654321
    li      s9, 0xfedcba01

    rdtime  t0
    sw      s6,  0(s0)              /* Write A0 */
    sw      s7,  4(s0)              /* Write A1 */
    sw      s8,  8(s0)              /* Write A2 */
    sw      s9, 12(s0)              /* Write A3 */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* =====================================================================
     * Sequence 4: Read A0, Read A1, Read A2, Read A3 00000024
     * ===================================================================== */
    la      a0, seq4
    call    uart_puts    
    rdtime  t0
    lw      s2,  0(s0)              /* Read A0 */
    lw      s3,  4(s0)              /* Read A1 */
    lw      s4,  8(s0)              /* Read A2 */
    lw      s5, 12(s0)              /* Read A3 */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* Verify Sequence 4 reads against s6..s9 */
    bne     s2, s6, .Lerr_seq4
    bne     s3, s7, .Lerr_seq4
    bne     s4, s8, .Lerr_seq4
    bne     s5, s9, .Lerr_seq4
    j       .Lseq5
.Lerr_seq4:
    la      a0, str_err_seq4
    call    uart_puts

    /* =====================================================================
     * Sequence 5: Write A0, Write B1, Write A2, Write B3 (distinct pattern) 00000057
     * ===================================================================== */
.Lseq5:
    la      a0, seq5
    call    uart_puts    
    li      s6, 0xa5a55a5a
    li      s7, 0xdeadbeef
    li      s8, 0xcafebabe
    li      s9, 0x0f1e2d3c

    rdtime  t0
    sw      s6,  0(s0)              /* Write A0 (0x800000) */
    sw      s7,  4(s1)              /* Write B1 (0x900004) */
    sw      s8,  8(s0)              /* Write A2 (0x800008) */
    sw      s9, 12(s1)              /* Write B3 (0x90000c) */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* =====================================================================
     * Sequence 6: Read A0, Read B1, Read A2, Read B3 0000007d
     * ===================================================================== */
    la      a0, seq6
    call    uart_puts    
    rdtime  t0
    lw      s2,  0(s0)              /* Read A0 (0x800000) */
    lw      s3,  4(s1)              /* Read B1 (0x900004) */
    lw      s4,  8(s0)              /* Read A2 (0x800008) */
    lw      s5, 12(s1)              /* Read B3 (0x90000c) */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* Verify Sequence 6 reads against s6..s9 */
    bne     s2, s6, .Lerr_seq6
    bne     s3, s7, .Lerr_seq6
    bne     s4, s8, .Lerr_seq6
    bne     s5, s9, .Lerr_seq6
    j       .Lseq7
.Lerr_seq6:
    la      a0, str_err_seq6
    call    uart_puts

    /* =====================================================================
     * Sequence 7: Write A0, Read A0
     * ===================================================================== */
.Lseq7:
    la      a0, seq7
    call    uart_puts    
    li      s6, 0xacadad12
    rdtime  t0
    sw      s6,  0(s0)              /* Write A0 (0x800000) */
    lw      s2,  0(s0)              /* Read A0 (0x800000) */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* Verify Sequence 7 reads */
    bne     s2, s6, .Lerr_seq7
    j       .Lseq8
.Lerr_seq7:
    la      a0, str_err_seq7
    call    uart_puts

    /* =====================================================================
     * Sequence 8: Write A0, Read A1
     * ===================================================================== */
.Lseq8:
    la      a0, seq8
    call    uart_puts    
    li      s6, 0xbedacaef
    li      s7, 0x9abcdef0
    rdtime  t0
    sw      s6,  0(s0)              /* Write A0 (0x800000) */
    lw      s2,  4(s0)              /* Read A1 (0x800000) */
    rdtime  t1

    sub     a0, t1, t0
    call    uart_print_hex
    la      a0, str_clks
    call    uart_puts

    /* Verify Sequence 8 read */
    bne     s2, s7, .Lerr_seq8
    j       .Ldone
.Lerr_seq8:
    la      a0, str_err_seq8
    call    uart_puts

    /* Epilogue */
.Ldone:
    lw      ra, 44(sp)
    lw      s0, 40(sp)
    lw      s1, 36(sp)
    lw      s2, 32(sp)
    lw      s3, 28(sp)
    lw      s4, 24(sp)
    lw      s5, 20(sp)
    lw      s6, 16(sp)
    lw      s7, 12(sp)
    lw      s8,  8(sp)
    lw      s9,  4(sp)
    addi    sp, sp, 48
    ret

    .size cache_test, .-cache_test
