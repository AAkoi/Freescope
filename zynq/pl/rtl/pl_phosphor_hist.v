`timescale 1ns/1ps
module pl_phosphor_hist #(
    parameter WIDTH = 512,
    parameter HEIGHT = 256,
    parameter DECAY_DIV = 4166667
)(
    input wire clk, input wire rst,
    input wire hit_valid, output wire hit_ready,
    input wire [8:0] hit_x, input wire [7:0] hit_y,
    input wire [7:0] hit_mask, input wire [1:0] channel,
    input wire sample_valid, input wire [7:0] sample_code, input wire [1:0] sample_channel,
    input wire hist_clear, output wire hist_ready,
    input wire [7:0] hist_addr, input wire [1:0] hist_channel, output reg [31:0] hist_data,
    output wire [15:0] lut_rgb565, output wire [3:0] pixel_heat,
    output wire pixel_valid, input wire pixel_ready, output wire [2:0] pixel_index,
    output wire [31:0] pixel_word, output reg decay_tick
);
    localparam PLANE_WORDS = WIDTH*((HEIGHT+7)/8);
    localparam WORDS = 4*PLANE_WORDS;
    localparam AW = $clog2(WORDS);
    localparam DW = DECAY_DIV < 2 ? 1 : $clog2(DECAY_DIV);
    localparam CLEAR=0, IDLE=1, UPDATE=2, SCAN_READ=3, SCAN_WRITE=4, EMIT=5;
    reg [2:0] state;
    (* ram_style="block" *) reg [31:0] heat_words [0:WORDS-1];
    reg [31:0] word_read, pixel_values;
    reg [AW-1:0] cursor;
    reg [DW-1:0] decay_counter;
    reg decay_pending;
    reg [7:0] mask;
    reg [2:0] pixel;
    reg [1:0] scan_channel;
    reg [AW-1:0] plane_index;
    reg [31:0] updated_word;
    integer n;

    wire [AW-1:0] hit_addr = channel*PLANE_WORDS + hit_y[7:3]*WIDTH + hit_x;
    wire issue_hit = hit_valid && hit_ready && hit_x < WIDTH && hit_y < HEIGHT;
    wire read_en = issue_hit || state == SCAN_READ;
    wire write_en = state == CLEAR || state == UPDATE || state == SCAN_WRITE;
    wire [AW-1:0] read_addr = issue_hit ? hit_addr : cursor;
    assign hit_ready = !rst && state == IDLE && !decay_pending;
    assign pixel_valid = !rst && state == EMIT;
    assign pixel_heat = pixel_values[pixel*4 +: 4];
    assign pixel_index = pixel;
    assign pixel_word = cursor;
    wire [5:0] heat_index = {pixel_heat, pixel_heat[3:2]};
    pl_heat_lut lut(.channel(scan_channel), .heat(heat_index), .rgb565(lut_rgb565));

    always @* begin
        updated_word = word_read;
        for (n=0; n<8; n=n+1) begin
            if (state == SCAN_WRITE)
                updated_word[n*4 +: 4] = word_read[n*4 +: 4] == 0 ? 4'd0 : word_read[n*4 +: 4] - 4'd1;
            else if (mask[n])
                updated_word[n*4 +: 4] = word_read[n*4 +: 4] >= 13 ? 4'd15 : word_read[n*4 +: 4] + 4'd2;
        end
    end

    always @(posedge clk) begin
        if (read_en) word_read <= heat_words[read_addr];
        if (write_en && !rst) heat_words[cursor] <= state == CLEAR ? 32'b0 : updated_word;
    end

    always @(posedge clk) begin
        if (rst) begin
            state <= CLEAR;
            cursor <= 0;
            decay_counter <= 0;
            decay_pending <= 0;
            decay_tick <= 0;
            pixel <= 0;
            scan_channel <= 0;
            plane_index <= 0;
            pixel_values <= 0;
            mask <= 0;
        end else begin
            decay_tick <= 0;
            case (state)
                CLEAR: begin
                    if (cursor == WORDS-1) state <= IDLE;
                    cursor <= cursor + 1'b1;
                end
                IDLE: begin
                    if (decay_pending) begin
                        cursor <= 0;
                        scan_channel <= 0;
                        plane_index <= 0;
                        decay_pending <= 0;
                        decay_tick <= 1;
                        state <= SCAN_READ;
                    end else if (issue_hit) begin
                        cursor <= hit_addr;
                        mask <= hit_mask;
                        state <= UPDATE;
                    end
                end
                UPDATE: state <= IDLE;
                SCAN_READ: state <= SCAN_WRITE;
                SCAN_WRITE: begin
                    pixel_values <= updated_word;
                    pixel <= 0;
                    state <= EMIT;
                end
                EMIT: if (pixel_ready) begin
                    pixel <= pixel + 1'b1;
                    if (pixel == 7) begin
                        if (plane_index == PLANE_WORDS-1) begin
                            scan_channel <= scan_channel + 1'b1;
                            plane_index <= 0;
                        end else plane_index <= plane_index + 1'b1;
                        cursor <= cursor + 1'b1;
                        state <= cursor == WORDS-1 ? IDLE : SCAN_READ;
                    end
                end
                default: state <= CLEAR;
            endcase
            if (state != CLEAR) begin
                if (decay_counter == DECAY_DIV-1) begin
                    decay_counter <= 0;
                    decay_pending <= 1;
                end else decay_counter <= decay_counter + 1'b1;
            end
        end
    end

    wire [31:0] hist_result [0:3];
    wire [3:0] ready;
    reg [1:0] read_channel;
    always @(posedge clk) read_channel <= hist_channel;
    always @* hist_data = hist_result[read_channel];
    assign hist_ready = &ready;
    genvar ch;
    generate for (ch=0; ch<4; ch=ch+1) begin: bins
        pl_hist_bank bank(
            .clk(clk), .rst(rst), .clear(hist_clear), .ready(ready[ch]),
            .valid(sample_valid && sample_channel == ch), .code(sample_code),
            .read_addr(hist_addr), .read_data(hist_result[ch])
        );
    end endgenerate
endmodule

module pl_hist_bank(
    input wire clk, input wire rst, input wire clear,
    output wire ready, input wire valid, input wire [7:0] code,
    input wire [7:0] read_addr, output reg [31:0] read_data
);
    // Independent read addresses for the increment pipeline and CPU readout.
    (* ram_style="block" *) reg [31:0] counts [0:255];
    (* ram_style="block" *) reg [31:0] snapshot [0:255];
    reg busy;
    reg [7:0] clear_addr;
    reg pending, increment_valid, last_write, older_write;
    reg [7:0] pending_addr, increment_addr, last_addr, older_addr;
    reg [31:0] count_read, staged_count, last_value, older_value;
    wire [31:0] previous =
        last_write && last_addr == increment_addr ? last_value :
        older_write && older_addr == increment_addr ? older_value : staged_count;
    wire [31:0] next_count = (&previous) ? previous : previous + 1'b1;
    wire wr = !rst && !clear && (busy || increment_valid);
    wire [7:0] wr_addr = busy ? clear_addr : increment_addr;
    wire [31:0] wr_data = busy ? 32'b0 : next_count;
    assign ready = !busy && !clear && !rst;

    always @(posedge clk) begin
        if (ready && valid) count_read <= counts[code];
        staged_count <= count_read;
        if (wr) begin
            counts[wr_addr] <= wr_data;
            snapshot[wr_addr] <= wr_data;
        end
        if (wr && wr_addr == read_addr) read_data <= wr_data;
        else read_data <= snapshot[read_addr];
    end

    always @(posedge clk) begin
        if (rst || clear) begin
            busy <= 1;
            clear_addr <= 0;
            pending <= 0;
            increment_valid <= 0;
            last_write <= 0;
            older_write <= 0;
        end else begin
            if (busy) begin
                clear_addr <= clear_addr + 1'b1;
                if (&clear_addr) busy <= 0;
            end
            pending <= ready && valid;
            pending_addr <= code;
            increment_valid <= pending;
            increment_addr <= pending_addr;
            older_write <= last_write;
            older_addr <= last_addr;
            older_value <= last_value;
            last_write <= wr && !busy;
            last_addr <= wr_addr;
            last_value <= wr_data;
        end
    end
endmodule
