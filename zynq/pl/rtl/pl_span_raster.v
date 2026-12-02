`timescale 1ns/1ps
module pl_span_raster #(
    parameter WIDTH = 512,
    parameter HEIGHT = 256
)(
    input wire clk, input wire rst, input wire enable,
    input wire sample_valid, output wire sample_ready,
    input wire [7:0] sample_code, input wire [1:0] sample_channel,
    output wire hit_valid, input wire hit_ready,
    output wire [8:0] hit_x, output wire [7:0] hit_y,
    output wire [1:0] hit_channel, output reg [7:0] hit_mask
);
    reg active, have_previous;
    reg [8:0] column, active_x;
    reg [7:0] previous_y, low_y, high_y;
    reg [4:0] group_y;
    reg [1:0] previous_channel;
    wire [15:0] scaled_code = (8'hff ^ sample_code)*HEIGHT;
    wire [7:0] y = scaled_code[15:8];
    wire connect = have_previous && column != 0 && previous_channel == sample_channel;
    wire [7:0] first_y = connect && previous_y < y ? previous_y : y;
    wire [7:0] last_y = connect && previous_y > y ? previous_y : y;
    assign sample_ready = !enable || !active;
    assign hit_valid = enable && active;
    assign hit_x = active_x;
    assign hit_y = {group_y,3'b0};
    assign hit_channel = previous_channel;

    integer i;
    always @* begin
        for (i=0; i<8; i=i+1)
            hit_mask[i] = hit_y+i >= low_y && hit_y+i <= high_y;
    end

    always @(posedge clk) begin
        if (rst || !enable) begin
            active <= 0;
            have_previous <= 0;
            column <= 0;
            active_x <= 0;
            previous_y <= 0;
            previous_channel <= 0;
            low_y <= 0;
            high_y <= 0;
            group_y <= 0;
        end else if (sample_valid && sample_ready) begin
            active <= 1;
            have_previous <= 1;
            previous_y <= y;
            previous_channel <= sample_channel;
            active_x <= column;
            column <= column == WIDTH-1 ? 9'b0 : column+1'b1;
            low_y <= first_y;
            high_y <= last_y;
            group_y <= first_y[7:3];
        end else if (hit_valid && hit_ready) begin
            if (group_y == high_y[7:3]) active <= 0;
            else group_y <= group_y+1'b1;
        end
    end
endmodule
