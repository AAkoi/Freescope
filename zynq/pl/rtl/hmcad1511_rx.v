`timescale 1ns/1ps
// Parallel frame-word receiver boundary. See hmcad1511_iserdes_lane for capture.
module hmcad1511_rx #(
    parameter LANES = 8,
    parameter ALIGN_WORD = 8'hF0
)(
    input wire clk, input wire rst,
    input wire [LANES*8-1:0] lane_words,
    input wire frame_valid,
    input wire [1:0] mode, // 0 Quad, 1 Dual, 2 Single
    input wire train_enable,
    input wire [LANES-1:0] lane_invert,
    output reg [63:0] tdata,
    output reg [7:0] tkeep,
    output reg tvalid, input wire tready,
    output reg frame_aligned
);
    reg [2:0] slip [0:LANES-1];
    reg [LANES*8-1:0] previous_words;
    reg previous_valid, previous_training;
    reg all_aligned;
    reg [3:0] aligned_count;
    integer i;
    reg [7:0] b;
    reg [15:0] window;
    reg [7:0] aligned_words [0:LANES-1];
    integer slot;
    always @(posedge clk) begin
        if (rst) begin
            tdata <= 0; tkeep <= 0; tvalid <= 0;
            aligned_count <= 0; frame_aligned <= 0;
            previous_words <= 0; previous_valid <= 0; previous_training <= 0;
            for (i=0;i<LANES;i=i+1) slip[i] <= 0;
        end else begin
            if (tvalid && tready) tvalid <= 0;
            if (frame_valid && (!tvalid || tready)) begin
                previous_words <= lane_words;
                previous_valid <= 1;
                previous_training <= train_enable;
                all_aligned = 1;
                for (i=0;i<LANES;i=i+1) begin
                    window = {previous_words[i*8 +: 8],lane_words[i*8 +: 8]};
                    b = window >> (8-slip[i]);
                    aligned_words[i] = b ^ {8{lane_invert[i]}};
                    if (aligned_words[i] != ALIGN_WORD) begin
                        all_aligned = 0;
                        if (train_enable && !frame_aligned && previous_valid)
                            slip[i] <= slip[i] + 1'b1;
                    end
                end
                if (train_enable) begin
                    if (all_aligned && previous_valid) begin
                        if (aligned_count == 4'd7) frame_aligned <= 1;
                        else aligned_count <= aligned_count + 1'b1;
                    end else aligned_count <= 0;
                end else if (previous_valid && !previous_training) begin
                    tdata <= 0;
                    // The modeled lane table is provisional until datasheet verification.
                    for (i=0;i<LANES;i=i+1) begin
                        case (mode)
                          2'd0: slot=i;
                          2'd1: slot=((i/2)/2)*4+(i%2)*2+((i/2)%2);
                          default: slot=(i%2)*4+i/2;
                        endcase
                        tdata[slot*8 +: 8] <= aligned_words[i];
                        tkeep[slot] <= 1;
                    end
                    if (LANES == 8) tkeep <= 8'hff;
                    tvalid <= 1;
                end
            end
        end
    end
endmodule

module hmcad1511_iserdes_lane #(
    parameter IDELAY_TAPS=0,parameter IOSTANDARD="DEFAULT",parameter REFCLK_FREQUENCY=200.0
)(input wire data_p,input wire data_n,input wire clk,input wire clk_div,
  input wire bitslip,input wire reset,output wire [7:0] parallel_word);
    wire pad_bit;
    wire delayed_bit;
    IBUFDS #(.DIFF_TERM("FALSE"),.IOSTANDARD(IOSTANDARD)) input_buffer
        (.I(data_p),.IB(data_n),.O(pad_bit));
    IDELAYE2 #(.IDELAY_TYPE("FIXED"),.IDELAY_VALUE(IDELAY_TAPS),.REFCLK_FREQUENCY(REFCLK_FREQUENCY)) input_delay
        (.IDATAIN(pad_bit),.DATAIN(1'b0),.C(clk_div),.CE(1'b0),.INC(1'b0),.LD(1'b0),
         .LDPIPEEN(1'b0),.REGRST(reset),.CNTVALUEIN(5'b0),.CINVCTRL(1'b0),.DATAOUT(delayed_bit),.CNTVALUEOUT());
    ISERDESE2 #(.DATA_RATE("DDR"),.DATA_WIDTH(8),.INTERFACE_TYPE("NETWORKING"),.IOBDELAY("IFD"),.SERDES_MODE("MASTER"))
        input_serdes(.D(delayed_bit),.DDLY(delayed_bit),.CLK(clk),.CLKB(~clk),.CLKDIV(clk_div),.BITSLIP(bitslip),
          .CE1(1'b1),.CE2(1'b1),.RST(reset),.SHIFTIN1(1'b0),.SHIFTIN2(1'b0),.O(),
          .Q1(parallel_word[7]),.Q2(parallel_word[6]),.Q3(parallel_word[5]),.Q4(parallel_word[4]),
          .Q5(parallel_word[3]),.Q6(parallel_word[2]),.Q7(parallel_word[1]),.Q8(parallel_word[0]),
          .OCLK(1'b0),.OCLKB(1'b0),.OFB(1'b0),.DYNCLKDIVSEL(1'b0),.DYNCLKSEL(1'b0));
endmodule
