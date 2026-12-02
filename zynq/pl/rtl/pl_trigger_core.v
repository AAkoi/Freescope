`timescale 1ns/1ps
module pl_trigger_core(
    input wire clk, input wire rst,
    input wire signed [7:0] sample, input wire sample_valid,
    input wire [1:0] slope, // Rising, falling, either. For width: positive, negative, either.
    input wire [1:0] kind, // Edge or pulse width.
    input wire signed [7:0] level, input wire [7:0] hysteresis,
    input wire [1:0] width_op, input wire [15:0] width_limit,
    input wire [15:0] holdoff_samples,
    output wire trigger, output wire trigger_rising,
    output wire signed [31:0] trig_offset,
    output reg [15:0] sample_index
);
    reg rise_armed, fall_armed, primed, high_state, have_transition;
    reg [16:0] pulse_age;
    reg [15:0] hold_count;
    reg signed [7:0] previous;
    wire signed [9:0] x = sample;
    wire signed [9:0] threshold = level;
    wire signed [9:0] band = {2'b0,hysteresis};
    wire signed [9:0] upper = threshold + ((band+10'sd1) >>> 1);
    wire signed [9:0] lower = threshold - (band >>> 1);
    wire rise_edge = rise_armed && x >= threshold;
    wire fall_edge = fall_armed && x <= threshold;
    wire width_rise = primed && !high_state && x >= upper;
    wire width_fall = primed && high_state && x < lower;
    wire edge_mode = kind == 0;
    wire rising = edge_mode ? rise_edge && slope != 1 : width_rise;
    wire width_match = width_op == 0 ? pulse_age < width_limit :
                       width_op == 1 ? pulse_age > width_limit :
                       width_op == 2 && pulse_age == width_limit;
    wire event_detected = edge_mode ? rising || (fall_edge && slope != 0) :
        kind == 1 && have_transition && width_match &&
        ((width_rise && slope != 0) || (width_fall && slope != 1));
    wire signed [9:0] prior_sample = previous;
    wire signed [9:0] crossing_level = edge_mode ? threshold : rising ? upper : lower;
    // Measure the position between the prior sample and the detecting sample.
    wire [9:0] numerator = rising ? crossing_level-prior_sample : prior_sample-crossing_level;
    wire [9:0] denominator = rising ? x-prior_sample : prior_sample-x;
    wire exact_sample = numerator >= denominator;

    reg [16:0] valid_pipe, rise_pipe;
    reg [15:0] index_pipe [0:16];
    reg [8:0] remainder_pipe [0:16];
    reg [8:0] divisor_pipe [0:16];
    wire [15:0] fraction;
    assign trigger = valid_pipe[16];
    assign trigger_rising = rise_pipe[16];
    assign trig_offset = {index_pipe[16],fraction};

    always @(posedge clk) begin
        if (rst) begin
            rise_armed <= 0;
            fall_armed <= 0;
            primed <= 0;
            high_state <= 0;
            have_transition <= 0;
            pulse_age <= 0;
            hold_count <= 0;
            previous <= 0;
            sample_index <= 0;
            valid_pipe[0] <= 0;
        end else begin
            valid_pipe[0] <= sample_valid && event_detected && hold_count == 0;
            if (sample_valid) begin
                sample_index <= sample_index + 1'b1;
                previous <= sample;
                if (event_detected && hold_count == 0) hold_count <= holdoff_samples;
                else if (hold_count != 0) hold_count <= hold_count - 1'b1;
                if (x < threshold-band) rise_armed <= 1;
                else if (rise_edge) rise_armed <= 0;
                if (x > threshold+band) fall_armed <= 1;
                else if (fall_edge) fall_armed <= 0;
                if (!primed) begin
                    high_state <= x >= upper;
                    primed <= 1;
                end else if (width_rise || width_fall) begin
                    high_state <= width_rise;
                    have_transition <= 1;
                    pulse_age <= 1;
                end else if (have_transition && !(&pulse_age)) pulse_age <= pulse_age + 1'b1;
            end
        end
        rise_pipe[0] <= rising;
        index_pipe[0] <= exact_sample ? sample_index : sample_index-1'b1;
        remainder_pipe[0] <= exact_sample ? 9'b0 : numerator[8:0];
        divisor_pipe[0] <= exact_sample ? 9'd1 : denominator[8:0];
    end

    genvar i;
    generate for (i=0; i<16; i=i+1) begin: division
        wire [9:0] shifted = {remainder_pipe[i],1'b0};
        wire [9:0] reduced = shifted - {1'b0,divisor_pipe[i]};
        reg [15-i:0] delayed_bit;
        assign fraction[15-i] = delayed_bit[15-i];
        always @(posedge clk) begin
            valid_pipe[i+1] <= !rst && valid_pipe[i];
            rise_pipe[i+1] <= rise_pipe[i];
            index_pipe[i+1] <= index_pipe[i];
            divisor_pipe[i+1] <= divisor_pipe[i];
            remainder_pipe[i+1] <= reduced[9] ? shifted[8:0] : reduced[8:0];
            delayed_bit <= (delayed_bit << 1) | !reduced[9];
        end
    end endgenerate
endmodule
