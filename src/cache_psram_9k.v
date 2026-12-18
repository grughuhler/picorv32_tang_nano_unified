// This module provides access to 8 MBytes of PSRAM (HyperRAM) that is
// integrated with the Gowin FPGA on the Tang Nano 9K.
//
// This done by means of a simple direct mapped 2 KByte cache built
// using a single BSRAM.  The cache has 64 lines of 32 bytes each.
// The cache operates write-though and does not allocate on
// write. This means a write to an address followed by a read of the
// same address will result in a miss.
//
// Single-PLL Clocking & Pure Single-Edge IOB Architecture.  
// - clk and clk_psram must have a phase difference of 180 degrees.
//   This is done by means of enabling CLKP fin the main system PLL
//   with a PSDA_SEL value of 1000.
//
// Performance Optimizations (while keeping the proven DFF-only IOB PHY):
// 1. CR0 = 16'h8FEE Configuration at Startup:
//    - 3-clock Initial Latency, Fixed 2x = 6 latency clocks (valid up to 83 MHz;
//      CA2 + 5 idle CK cycles), cutting 12 clk cycles off every read & write.
//    - 16-byte (8-word) wrapped burst per die = 32-byte (8-word) cache-line wrap
//      across both dies, enabling true Critical-Word-First cache refills.
// 2. Critical-Word-First + Early CPU Restart on Read Misses:
//    - Burst starts directly at req_addr[2:0]; ready & data_o are asserted to
//      release PicoRV32 as soon as Word 0 arrives (~23 wait clks), while the
//      remaining 7 words finish filling the BSRAM in the background.
// 3. 1-Deep Posted Write Buffer:
//    - Single writes complete in 2 wait clks (updating BSRAM immediately on hit)
//      while the PSRAM write drains in the background; subsequent Read Hits
//      continue to be served in 2 wait clks without waiting for PSRAM write drain.
//
// This file is mostly AI-generated under humans guidance. Still, perhaps don't
// trust it 100% for anything important.

module cache_psram_9k #(
    parameter SIM_FAST_INIT = 0 // 1 = shorten >150 us tVCS wait for simulation (untested)
) (
   input wire        clk,
   input wire        clk_psram,
   input wire        reset_n,

   // PicoRV32-style 32-bit word interface
   input wire        sel,
   input wire [3:0]  wstrb,
   input wire [20:0] addr, // word address, 2M x 32-bit words = 8 MB
   input wire [31:0] data_i,
   output reg        ready,
   output reg [31:0] data_o,

   // GW1NR-9 embedded SiP PSRAM ports (2 x 32 Mbit HyperRAM dies; no .cst)
   output wire [1:0] O_psram_ck,
   output wire [1:0] O_psram_ck_n,
   output wire [1:0] O_psram_cs_n,
   output wire [1:0] O_psram_reset_n,
   inout wire [15:0] IO_psram_dq,
   inout wire [1:0]  IO_psram_rwds
);

   // =========================================================================
   // Timing & Configuration Constants (valid across 21 MHz .. 39 MHz)
   // =========================================================================
   // Hardware RESET# low width: 32 clks = 820 ns @ 39 MHz (>= 200 ns tRP)
   localparam [12:0] T_RST_PULSE_CNT = 13'd31;
   // Post-reset wait tVCS: 8000 clks = 205 us @ 39 MHz, 242 us @ 33 MHz (>= 150 us)
   localparam [12:0] T_INIT_WAIT_CNT = (SIM_FAST_INIT != 0) ? 13'd15 : 13'd7999;
   // Inter-transaction recovery: >= 4 clks total CS#=1 (>= 102 ns @ 39 MHz >= 36 ns tRWR)
   localparam [1:0]  T_RWR_CNT       = 2'd2;

   // Configuration Register 0 (CR0 = 16'h8FEE, W955D8MBYA Table 8):
   //   [15]    = 1    : Normal operation
   //   [14:12] = 000  : 50 ohm drive strength (default)
   //   [11:8]  = 1111 : Reserved (default)
   //   [7:4]   = 1110 : 3-clock Initial Latency (<= 83 MHz; our CK is 10.5..19.5 MHz)
   //   [3]     = 1    : Fixed 2x Initial Latency (6 latency clocks = CA2 + 5 idle)
   //   [2]     = 1    : Legacy wrapped burst
   //   [1:0]   = 10   : 16-byte (8 x 16-bit word) wrap per die = 8 x 32-bit cache line
   localparam [15:0] CR0_VAL = 16'b1_000_1111_1110_1_1_10; // 16'h8FEE

   // =========================================================================
   // Internal Handshake Between Cache FSM and PSRAM Core FSM
   // =========================================================================
   reg               ps_req;
   reg               ps_ack;
   reg               ps_we;          // 1 = single 32-bit masked write, 0 = 8-word burst read
   reg [20:0]        ps_word_addr;   // [20:9]=row, [8:3]=half-page, [2:0]=starting word
   reg [31:0]        ps_wdata;
   reg [3:0]         ps_wstrb;
   reg [31:0]        ps_rdata;
   reg               ps_rvalid;      // Pulses 8 times during a cache-line burst read
   reg               ps_done;        // Pulses 1 cycle when read burst or write completes

   // =========================================================================
   // SECTION 2 STATE DECLARATIONS (referenced by ps_idle in Section 1)
   // =========================================================================
   localparam [2:0]  PS_RESET_PULSE = 3'd0;
   localparam [2:0]  PS_INIT_WAIT   = 3'd1;
   localparam [2:0]  PS_INIT_CR0    = 3'd2;
   localparam [2:0]  PS_IDLE        = 3'd3;
   localparam [2:0]  PS_WRITE       = 3'd4;
   localparam [2:0]  PS_READ        = 3'd5;
   localparam [2:0]  PS_RWR         = 3'd6;

   reg [2:0]         ps_state;
   wire              ps_idle = (ps_state == PS_IDLE) && !ps_req;

   // =========================================================================
   // SECTION 1: 1-BSRAM Direct-Mapped Cache (Critical-Word-First + Posted Write)
   // =========================================================================
   // Address split (matches HyperRAM 8-word Half-Page alignment):
   //   addr[2:0]  = 3-bit word offset within 8-word cache line (CA[2:0])
   //   addr[8:3]  = 6-bit line index, 64 lines                 (CA[21:16])
   //   addr[20:9] = 12-bit tag                                 (CA[33:22])

   localparam [1:0]  C_IDLE   = 2'd0;
   localparam [1:0]  C_CHECK  = 2'd1;
   localparam [1:0]  C_REFILL = 2'd2;

   reg [1:0]         c_state;
   reg [20:0]        req_addr;
   reg [3:0]         req_wstrb;
   reg [31:0]        req_wdata;
   reg [2:0]         refill_word_off; // Wraps modulo 8 starting at critical word req_addr[2:0]
   reg               first_word_sent; // Asserted once critical Word 0 has released the CPU

   // Valid bits in FFs for single-cycle reset invalidation
   reg [63:0]        valid_bits;
   reg               valid_r;

   // Tag RAM: 64 x 12 bits (synchronous 1-cycle read to match BSRAM latency)
   reg [11:0]        tag_mem [0:63];
   reg [11:0]        tag_rdata;
   wire [5:0]        tag_raddr = (c_state == C_IDLE) ? addr[8:3] : req_addr[8:3];

   // Data RAM: 512 x 32 bits -> infers 1 single-port 512x32 Gowin BSRAM.
   reg [31:0]        cache_data [0:511];
   reg [31:0]        bram_rdata;
   reg [8:0]         bram_addr;
   reg               bram_we;
   reg [31:0]        bram_wdata;

   wire              cache_hit = valid_r && (tag_rdata == req_addr[20:9]);

   wire [31:0]       merged_wdata = {
                                     req_wstrb[3] ? req_wdata[31:24] : bram_rdata[31:24],
                                     req_wstrb[2] ? req_wdata[23:16] : bram_rdata[23:16],
                                     req_wstrb[1] ? req_wdata[15:8]  : bram_rdata[15:8],
                                     req_wstrb[0] ? req_wdata[7:0]   : bram_rdata[7:0]
                                     };

   always @(*) begin
      bram_addr  = req_addr[8:0];
      bram_we    = 1'b0;
      bram_wdata = merged_wdata;

      case (c_state)
        C_IDLE: begin
           bram_addr = addr[8:0];
        end
        C_CHECK: begin
           bram_addr  = req_addr[8:0];
           bram_we    = (req_wstrb != 4'b0000) && ps_idle && cache_hit;
           bram_wdata = merged_wdata;
        end
        C_REFILL: begin
           bram_addr  = {req_addr[8:3], refill_word_off};
           bram_we    = ps_rvalid;
           bram_wdata = ps_rdata;
        end
        default: begin
           bram_addr  = req_addr[8:0];
        end
      endcase
   end

   // Single-port 512x32 BSRAM (no reset or byte-enables so synthesis maps to 1 SP BSRAM)
   always @(posedge clk) begin
      if (bram_we) begin
         cache_data[bram_addr] <= bram_wdata;
      end
      bram_rdata <= cache_data[bram_addr];
   end

   // Tag RAM (no reset; valid_bits gates tag comparisons)
   always @(posedge clk) begin
      if (c_state == C_REFILL && ps_done) begin
         tag_mem[req_addr[8:3]] <= req_addr[20:9];
      end
      tag_rdata <= tag_mem[tag_raddr];
   end

   always @(posedge clk) begin
      if (!reset_n) begin
         c_state         <= C_IDLE;
         ready           <= 1'b0;
         data_o          <= 32'd0;
         req_addr        <= 21'd0;
         req_wstrb       <= 4'd0;
         req_wdata       <= 32'd0;
         refill_word_off <= 3'd0;
         first_word_sent <= 1'b0;
         valid_bits      <= 64'd0;
         valid_r         <= 1'b0;
         ps_req          <= 1'b0;
         ps_we           <= 1'b0;
         ps_word_addr    <= 21'd0;
         ps_wdata        <= 32'd0;
         ps_wstrb        <= 4'd0;
      end else begin
         ready <= 1'b0;

         if (ps_ack) begin
            ps_req <= 1'b0;
         end

         case (c_state)
           C_IDLE: begin
              // Guard with !ready so we do not re-latch the finishing transfer
              if (sel && !ready) begin
                 req_addr  <= addr;
                 req_wstrb <= wstrb;
                 req_wdata <= data_i;
                 valid_r   <= valid_bits[addr[8:3]];
                 c_state   <= C_CHECK;
              end
           end

           C_CHECK: begin
              if (req_wstrb == 4'b0000) begin
                 // Read Hit: served immediately from BSRAM even if a posted
                 // PSRAM write is still draining in the background!
                 if (cache_hit) begin
                    data_o  <= bram_rdata;
                    ready   <= 1'b1;
                    c_state <= C_IDLE;
                 end else if (ps_idle) begin
                    // Read Miss: start Critical-Word-First wrapped burst at req_addr
                    ps_req                    <= 1'b1;
                    ps_we                     <= 1'b0;
                    ps_word_addr              <= req_addr;
                    refill_word_off           <= req_addr[2:0];
                    first_word_sent           <= 1'b0;
                    valid_bits[req_addr[8:3]] <= 1'b0;
                    c_state                   <= C_REFILL;
                 end
              end else begin
                 // Posted Write: as soon as PSRAM core is idle, hand off the
                 // write (updating BSRAM immediately on hit) and release CPU!
                 if (ps_idle) begin
                    ps_req       <= 1'b1;
                    ps_we        <= 1'b1;
                    ps_word_addr <= req_addr;
                    ps_wdata     <= req_wdata;
                    ps_wstrb     <= req_wstrb;
                    ready        <= 1'b1;
                    c_state      <= C_IDLE;
                 end
              end
           end

           C_REFILL: begin
              if (ps_rvalid) begin
                 if (!first_word_sent) begin
                    // Critical word (Word 0) has arrived: release CPU now
                    // while Words 1..7 continue filling BSRAM!
                    data_o          <= ps_rdata;
                    ready           <= 1'b1;
                    first_word_sent <= 1'b1;
                 end
                 refill_word_off <= refill_word_off + 3'd1;
              end

              if (ps_done) begin
                 if (!first_word_sent) begin
                    ready <= 1'b1;
                 end
                 valid_bits[req_addr[8:3]] <= 1'b1;
                 c_state <= C_IDLE;
              end
           end

           default: begin
              c_state <= C_IDLE;
           end
         endcase
      end
   end

   // =========================================================================
   // SECTION 2: Lockstep Dual-Die DDR HyperRAM Controller (21 MHz - 39 MHz)
   // =========================================================================
   // Configured via CR0 = 16'h8FEE at startup:
   //   - Initial Latency = 3, Fixed 2x Latency = 6 CK cycles (CA2 + 5 idle)
   //   - 16-byte (8-word) wrapped burst per die = 8 x 32-bit word cache line
   // Each half_cnt step is 1 system clk = 1 DDR half-clock (CK rises on odd
   // half_cnt via clk_psram, falls on even half_cnt via clk_psram).

   reg [12:0] init_cnt;
   reg [5:0]  half_cnt;        // DDR half-clock step counter
   reg [1:0]  rwr_cnt;

   reg [20:0] lat_addr;
   reg [31:0] lat_wdata;
   reg [3:0]  lat_wstrb;

   // Read capture registers
   reg [3:0]  rd_cnt;          // 0..8 captured 32-bit words
   reg        rd_started;      // Locked onto first rising RWDS strobe
   reg        rd_phase_b;      // 0 = expecting Byte A, 1 = expecting Byte B
   reg        rd_tail_done;    // 1-cycle guard after CK stops before CS# rises
   reg [15:0] byte_a_hold;     // Holds {Die1_ByteA, Die0_ByteA} across half-clock

   // Clock level registers in clk domain feeding clk_psram (225 deg) IOB DFFs
   reg        ck_val_r;
   reg        ck_n_val_r;

   // Command-Address 16-bit halfwords for memory space transactions:
   wire        ca_is_read = (ps_state == PS_READ);
   wire [15:0] mem_ca0    = {ca_is_read, 2'b00, 11'd0, lat_addr[20:19]};
   wire [15:0] mem_ca1    = lat_addr[18:3];
   wire [15:0] mem_ca2    = {13'd0, lat_addr[2:0]};

   reg         cur_rst_n;
   reg         cur_cs_n;
   reg         cur_ck;
   reg         cur_dq_oe;
   reg [15:0]  cur_dq_out;     // {Die1[7:0], Die0[7:0]}
   reg         cur_rwds_oe;
   reg [1:0]   cur_rwds_out;   // Active-high write byte mask (1 = mask, 0 = write)

   always @(*) begin
      cur_rst_n    = 1'b1;
      cur_cs_n     = 1'b1;
      cur_ck       = 1'b0;
      cur_dq_oe    = 1'b0;
      cur_dq_out   = 16'd0;
      cur_rwds_oe  = 1'b0;
      cur_rwds_out = 2'b00;

      case (ps_state)
        PS_RESET_PULSE: begin
           cur_rst_n = 1'b0;
           cur_cs_n  = 1'b1;
        end

        PS_INIT_WAIT: begin
           cur_rst_n = 1'b1;
           cur_cs_n  = 1'b1;
        end

        // Zero-latency Register Write to CR0 (CA = 48'h6000_0100_0000, RG = 16'h8FEE):
        //   half_cnt 0    : CS#=0 setup while CK=0, CK#=1; pre-drive 8'h60
        //   half_cnt 1..2 : CA0 = 16'h6000 (CK #0)
        //   half_cnt 3..4 : CA1 = 16'h0100 (CK #1)
        //   half_cnt 5..6 : CA2 = 16'h0000 (CK #2)
        //   half_cnt 7..8 : RG  = CR0_VAL  (CK #3; RWDS kept Hi-Z per Section 9.2)
        //   half_cnt 9    : hold CS#=0 with CK=0, CK#=1 past negedge CK #3
        //   half_cnt 10   : raise CS#=1 while CK=0, CK#=1
        PS_INIT_CR0: begin
           if (half_cnt <= 6'd9) begin
              cur_cs_n = 1'b0;
           end

           if (half_cnt >= 6'd1 && half_cnt <= 6'd8) begin
              cur_ck = half_cnt[0];
           end

           case (half_cnt)
             6'd0, 6'd1: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {8'h60, 8'h60};
             end
             6'd2, 6'd4, 6'd5, 6'd6: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {8'h00, 8'h00};
             end
             6'd3: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {8'h01, 8'h01};
             end
             6'd7: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {CR0_VAL[15:8], CR0_VAL[15:8]};
             end
             6'd8: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {CR0_VAL[7:0], CR0_VAL[7:0]};
             end
             default: begin
             end
           endcase
        end

        // Single 32-bit masked Memory Write (6-clock Fixed Latency = CA2 + 5 idle):
        //   half_cnt 0      : CS#=0 setup while CK=0, CK#=1; pre-drive CA0_A
        //   half_cnt 1..4   : CA0..CA1 (CK #0..#1; RWDS Hi-Z driven by PSRAM)
        //   half_cnt 5..6   : CA2      (CK #2 = Latency clock 1 of 6)
        //   half_cnt 7..14  : 4 Latency clocks (CK #3..#6 = Latency 2..5; turnaround)
        //   half_cnt 15..16 : 6th Latency clock (CK #7; RWDS=0 preamble for tDMV)
        //   half_cnt 17..18 : 1 Write Data clock (CK #8: Byte A then Byte B + ~wstrb)
        //   half_cnt 19     : hold CS#=0 with CK=0, CK#=1 past negedge CK #8
        //   half_cnt 20     : raise CS#=1 while CK=0, CK#=1
        PS_WRITE: begin
           if (half_cnt <= 6'd19) begin
              cur_cs_n = 1'b0;
           end

           if (half_cnt >= 6'd1 && half_cnt <= 6'd18) begin
              cur_ck = half_cnt[0];
           end

           case (half_cnt)
             6'd0, 6'd1: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca0[15:8], mem_ca0[15:8]};
             end
             6'd2: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca0[7:0], mem_ca0[7:0]};
             end
             6'd3: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca1[15:8], mem_ca1[15:8]};
             end
             6'd4: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca1[7:0], mem_ca1[7:0]};
             end
             6'd5: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca2[15:8], mem_ca2[15:8]};
             end
             6'd6: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca2[7:0], mem_ca2[7:0]};
             end
             6'd15, 6'd16: begin
                cur_rwds_oe  = 1'b1;
                cur_rwds_out = 2'b00;
             end
             6'd17: begin
                cur_dq_oe    = 1'b1;
                cur_dq_out   = {lat_wdata[31:24], lat_wdata[15:8]};
                cur_rwds_oe  = 1'b1;
                cur_rwds_out = {~lat_wstrb[3], ~lat_wstrb[1]};
             end
             6'd18: begin
                cur_dq_oe    = 1'b1;
                cur_dq_out   = {lat_wdata[23:16], lat_wdata[7:0]};
                cur_rwds_oe  = 1'b1;
                cur_rwds_out = {~lat_wstrb[2], ~lat_wstrb[0]};
             end
             default: begin
             end
           endcase
        end

        // 8-word (32-byte) Critical-Word-First Wrapped Burst Read (6-clock Fixed Latency):
        //   half_cnt 0      : CS#=0 setup while CK=0, CK#=1; pre-drive CA0_A
        //   half_cnt 1..4   : CA0..CA1 (CK #0..#1)
        //   half_cnt 5..6   : CA2      (CK #2 = Latency clock 1 of 6)
        //   half_cnt 7..16  : 5 Fixed Latency clocks (CK #3..#7; PSRAM holds RWDS=0)
        //   half_cnt 17..32 : 8 Read Data clocks (CK #8..#15; Word 0 = critical word)
        //   half_cnt 33..34 : 1 tail clock (CK #16, Datasheet Table 14 Note 3)
        //   half_cnt 35     : hold CS#=0 with CK=0, CK#=1 past last negedge CK
        //   half_cnt 36+    : raise CS#=1 once all 8 words + guard cycle complete
        PS_READ: begin
           if (!rd_tail_done) begin
              cur_cs_n = 1'b0;
           end

           if (half_cnt >= 6'd1 && (half_cnt <= 6'd34 || (rd_cnt < 4'd8 && half_cnt <= 6'd40))) begin
              cur_ck = half_cnt[0];
           end

           case (half_cnt)
             6'd0, 6'd1: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca0[15:8], mem_ca0[15:8]};
             end
             6'd2: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca0[7:0], mem_ca0[7:0]};
             end
             6'd3: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca1[15:8], mem_ca1[15:8]};
             end
             6'd4: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca1[7:0], mem_ca1[7:0]};
             end
             6'd5: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca2[15:8], mem_ca2[15:8]};
             end
             6'd6: begin
                cur_dq_oe  = 1'b1;
                cur_dq_out = {mem_ca2[7:0], mem_ca2[7:0]};
             end
             default: begin
             end
           endcase
        end

        default: begin
        end
      endcase
   end

   // =========================================================================
   // Dedicated Gowin IOB Flip-Flops (INFF, OUTFF, TCFF) + IOBUF Primitives
   // =========================================================================
   always @(posedge clk) begin
      if (!reset_n) begin
         ck_val_r   <= 1'b0;
         ck_n_val_r <= 1'b1;
      end else begin
         ck_val_r   <= cur_ck;
         ck_n_val_r <= ~cur_ck;
      end
   end

   wire        cs_n_d     = reset_n ? cur_cs_n     : 1'b1;
   wire        rst_n_d    = reset_n ? cur_rst_n    : 1'b0;
   wire        dq_oen_d   = reset_n ? ~cur_dq_oe   : 1'b1;
   wire        rwds_oen_d = reset_n ? ~cur_rwds_oe : 1'b1;

   wire [15:0] dq_in_r;
   wire [1:0]  rwds_in_r;

   // Per-channel CK, CK#, CS#, RESET#, and RWDS I/O cells
   genvar      ch;
   generate
      for (ch = 0; ch < 2; ch = ch + 1) begin : gen_ctrl_io
         wire rwds_out_w;
         wire rwds_oen_w;
         wire rwds_in_w;

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b0)
               ) u_ck_ff (
                          .Q(O_psram_ck[ch]),
                          .D(ck_val_r),
                          .CLK(clk_psram)
                          );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b1)
               ) u_ck_n_ff (
                            .Q(O_psram_ck_n[ch]),
                            .D(ck_n_val_r),
                            .CLK(clk_psram)
                            );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b1)
               ) u_cs_n_ff (
                            .Q(O_psram_cs_n[ch]),
                            .D(cs_n_d),
                            .CLK(clk)
                            );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b0)
               ) u_rst_n_ff (
                             .Q(O_psram_reset_n[ch]),
                             .D(rst_n_d),
                             .CLK(clk)
                             );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b0)
               ) u_rwds_out_ff (
                                .Q(rwds_out_w),
                                .D(cur_rwds_out[ch]),
                                .CLK(clk)
                                );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b1)
               ) u_rwds_oen_ff (
                                .Q(rwds_oen_w),
                                .D(rwds_oen_d),
                                .CLK(clk)
                                );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b0)
               ) u_rwds_in_ff (
                               .Q(rwds_in_r[ch]),
                               .D(rwds_in_w),
                               .CLK(clk)
                               );

         IOBUF u_rwds_iobuf (
                             .O(rwds_in_w),
                             .IO(IO_psram_rwds[ch]),
                             .I(rwds_out_w),
                             .OEN(rwds_oen_w)
                             );
      end
   endgenerate

   // 16-bit bidirectional DQ bus (Die 0 = [7:0], Die 1 = [15:8])
   genvar     i;
   generate
      for (i = 0; i < 16; i = i + 1) begin : gen_dq_io
         wire dq_out_w;
         wire dq_oen_w;
         wire dq_in_w;

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b0)
               ) u_dq_out_ff (
                              .Q(dq_out_w),
                              .D(cur_dq_out[i]),
                              .CLK(clk)
                              );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b1)
               ) u_dq_oen_ff (
                              .Q(dq_oen_w),
                              .D(dq_oen_d),
                              .CLK(clk)
                              );

         (* syn_useioff = 1, syn_preserve = 1 *)
         DFF #(
               .INIT(1'b0)
               ) u_dq_in_ff (
                             .Q(dq_in_r[i]),
                             .D(dq_in_w),
                             .CLK(clk)
                             );

         IOBUF u_dq_iobuf (
                           .O(dq_in_w),
                           .IO(IO_psram_dq[i]),
                           .I(dq_out_w),
                           .OEN(dq_oen_w)
                           );
      end
   endgenerate

   // =========================================================================
   // Main PSRAM Sequencer & Strobe-Aligned Read Deserializer
   // =========================================================================
   always @(posedge clk) begin
      if (!reset_n) begin
         ps_state     <= PS_RESET_PULSE;
         init_cnt     <= T_RST_PULSE_CNT;
         half_cnt     <= 6'd0;
         rwr_cnt      <= 2'd0;
         lat_addr     <= 21'd0;
         lat_wdata    <= 32'd0;
         lat_wstrb    <= 4'd0;
         rd_cnt       <= 4'd0;
         rd_started   <= 1'b0;
         rd_phase_b   <= 1'b0;
         rd_tail_done <= 1'b0;
         byte_a_hold  <= 16'd0;
         ps_ack       <= 1'b0;
         ps_rdata     <= 32'd0;
         ps_rvalid    <= 1'b0;
         ps_done      <= 1'b0;
      end else begin
         ps_ack    <= 1'b0;
         ps_rvalid <= 1'b0;
         ps_done   <= 1'b0;

         case (ps_state)
           PS_RESET_PULSE: begin
              if (init_cnt == 13'd0) begin
                 init_cnt <= T_INIT_WAIT_CNT;
                 ps_state <= PS_INIT_WAIT;
              end else begin
                 init_cnt <= init_cnt - 13'd1;
              end
           end

           PS_INIT_WAIT: begin
              if (init_cnt == 13'd0) begin
                 half_cnt <= 6'd0;
                 ps_state <= PS_INIT_CR0;
              end else begin
                 init_cnt <= init_cnt - 13'd1;
              end
           end

           PS_INIT_CR0: begin
              if (half_cnt == 6'd10) begin
                 rwr_cnt  <= T_RWR_CNT - 2'd1;
                 ps_state <= PS_RWR;
              end else begin
                 half_cnt <= half_cnt + 6'd1;
              end
           end

           PS_IDLE: begin
              if (ps_req) begin
                 ps_ack       <= 1'b1;
                 lat_addr     <= ps_word_addr;
                 lat_wdata    <= ps_wdata;
                 lat_wstrb    <= ps_wstrb;
                 half_cnt     <= 6'd0;
                 rd_cnt       <= 4'd0;
                 rd_started   <= 1'b0;
                 rd_phase_b   <= 1'b0;
                 rd_tail_done <= 1'b0;
                 ps_state     <= ps_we ? PS_WRITE : PS_READ;
              end
           end

           PS_WRITE: begin
              if (half_cnt == 6'd20) begin
                 ps_done  <= 1'b1;
                 rwr_cnt  <= T_RWR_CNT - 2'd1;
                 ps_state <= PS_RWR;
              end else begin
                 half_cnt <= half_cnt + 6'd1;
              end
           end

           PS_READ: begin
              if (half_cnt < 6'd63) begin
                 half_cnt <= half_cnt + 6'd1;
              end

              // Arm RWDS rising-edge lock inside the RWDS=0 latency window
              // (CA finishes at half_cnt 6; RWDS=0 from half_cnt 9..18).
              if (half_cnt >= 6'd12 && rd_cnt < 4'd8) begin
                 if (!rd_started) begin
                    if ((|rwds_in_r) || (half_cnt == 6'd26)) begin
                       byte_a_hold <= dq_in_r;
                       rd_started  <= 1'b1;
                       rd_phase_b  <= 1'b1;
                    end
                 end else if (rd_phase_b) begin
                    ps_rdata   <= {
                                   byte_a_hold[15:8], dq_in_r[15:8],
                                   byte_a_hold[7:0],  dq_in_r[7:0]
                                   };
                    ps_rvalid  <= 1'b1;
                    rd_cnt     <= rd_cnt + 4'd1;
                    rd_phase_b <= 1'b0;
                 end else begin
                    byte_a_hold <= dq_in_r;
                    rd_phase_b  <= 1'b1;
                 end
              end

              // Hold CS#=0 for 1 clean guard cycle with CK=0 after all 8
              // words and the tail clock have completed, then finish.
              if (!rd_tail_done) begin
                 if (half_cnt >= 6'd35 && rd_cnt == 4'd8) begin
                    rd_tail_done <= 1'b1;
                 end
              end else begin
                 ps_done  <= 1'b1;
                 rwr_cnt  <= T_RWR_CNT - 2'd1;
                 ps_state <= PS_RWR;
              end
           end

           PS_RWR: begin
              if (rwr_cnt == 2'd0) begin
                 ps_state <= PS_IDLE;
              end else begin
                 rwr_cnt <= rwr_cnt - 2'd1;
              end
           end

           default: begin
              ps_state <= PS_IDLE;
           end
         endcase
      end
   end

endmodule
