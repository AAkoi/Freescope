`timescale 1ns/1ps
module freescope_pl_top #(
 parameter PHOS_WIDTH=512, parameter PHOS_HEIGHT=256
)(input wire clk,input wire rst,
 input wire [63:0] adc_lane_words,input wire adc_frame_valid,input wire [1:0] adc_mode,
 input wire adc_train,input wire [7:0] adc_lane_invert,input wire adc_twos_complement,
 output wire adc_aligned,output wire adc_ready,input wire [1:0] acquisition_channel,
 input wire [1:0] trig_slope,input wire [1:0] trig_kind,input wire signed [7:0] trig_level,
 input wire [7:0] trig_hysteresis,input wire [1:0] trig_width_op,input wire [15:0] trig_width,
 input wire [15:0] trig_holdoff,
 output wire trigger,output wire trigger_rising,output wire signed [31:0] trig_offset,
 input wire raster_enable,input wire hit_valid,output wire hit_ready,input wire [8:0] hit_x,input wire [7:0] hit_y,
 input wire [7:0] hit_mask,input wire [1:0] channel,input wire hist_clear,
 output wire hist_ready,
 output wire pixel_valid,input wire pixel_ready,output wire [15:0] pixel_rgb565,
 output wire [31:0] pixel_word,output wire [2:0] pixel_index,output wire [3:0] pixel_heat,output wire decay_tick,
 output wire [31:0] m_awaddr,output wire [7:0] m_awlen,output wire [2:0] m_awsize,output wire [1:0] m_awburst,
 output wire m_awvalid,input wire m_awready,output wire [63:0] m_wdata,output wire [7:0] m_wstrb,
 output wire m_wlast,output wire m_wvalid,input wire m_wready,input wire [1:0] m_bresp,input wire m_bvalid,output wire m_bready,
 input wire [12:0] axil_awaddr,input wire axil_awvalid,output wire axil_awready,input wire [31:0] axil_wdata,
 input wire [3:0] axil_wstrb,input wire axil_wvalid,output wire axil_wready,output wire [1:0] axil_bresp,output wire axil_bvalid,input wire axil_bready,
 input wire [12:0] axil_araddr,input wire axil_arvalid,output wire axil_arready,output wire [31:0] axil_rdata,
 output wire [1:0] axil_rresp,output wire axil_rvalid,input wire axil_rready,
 output wire irq,output wire [31:0] capability_magic,output wire [31:0] capability_version,
 output wire [31:0] capability_features);
 wire [63:0] rx_data;wire [7:0] rx_keep;wire rx_valid;wire dma_ready;
 reg [63:0] sample_word;
 reg [3:0] samples_remaining;
 reg [1:0] sample_channel;
 reg twos_complement;
 wire raster_sample_ready, raster_hit_valid, phos_hit_ready;
 wire [8:0] raster_x;
 wire [7:0] raster_y, raster_mask;
 wire [1:0] raster_channel;
 wire sample_valid = !rst && samples_remaining != 0 && hist_ready && raster_sample_ready;
 wire can_load = hist_ready && (samples_remaining == 0 || (samples_remaining == 1 && sample_valid));
 wire consume_ready = dma_ready && can_load;
 wire [2:0] first_slot = adc_mode == 0 ? {acquisition_channel,1'b0} :
                         adc_mode == 1 ? {acquisition_channel[0],2'b0} : 3'b0;
 wire [7:0] ordered_code = sample_word[7:0] ^ (twos_complement ? 8'h80 : 8'h00);
 reg [9:0] histogram_selector;
 wire [31:0] hist_data;
 wire [15:0] trig_index;
 wire [31:0] wrptr,ringbase,ringsize;
 assign adc_ready = !rx_valid || consume_ready;
 assign hit_ready = !raster_enable && phos_hit_ready;
 always @(posedge clk) begin
  if (rst) histogram_selector <= 0;
  else if (axil_arvalid && axil_arready) histogram_selector <= axil_araddr[11:2];
 end
 always @(posedge clk) begin
  if (rst) begin
   sample_word <= 0;
   samples_remaining <= 0;
   sample_channel <= 0;
   twos_complement <= 0;
  end else if (rx_valid && consume_ready) begin
   sample_word <= rx_data >> (first_slot*8);
   samples_remaining <= adc_mode == 0 ? 4'd2 : adc_mode == 1 ? 4'd4 : 4'd8;
   sample_channel <= adc_mode == 0 ? acquisition_channel :
                     adc_mode == 1 ? {1'b0,acquisition_channel[0]} : 2'b0;
   twos_complement <= adc_twos_complement;
  end else if (sample_valid) begin
   sample_word <= {8'b0,sample_word[63:8]};
   samples_remaining <= samples_remaining-1'b1;
  end
 end
 hmcad1511_rx rx(.clk(clk),.rst(rst),.lane_words(adc_lane_words),.frame_valid(adc_frame_valid),.mode(adc_mode),
  .train_enable(adc_train),.lane_invert(adc_lane_invert),.tdata(rx_data),.tkeep(rx_keep),.tvalid(rx_valid),.tready(consume_ready),.frame_aligned(adc_aligned));
 pl_trigger_core trig(.clk(clk),.rst(rst),.sample($signed(ordered_code ^ 8'h80)),.sample_valid(sample_valid),
  .slope(trig_slope),.kind(trig_kind),.level(trig_level),.hysteresis(trig_hysteresis),.width_op(trig_width_op),
  .width_limit(trig_width),.holdoff_samples(trig_holdoff),.trigger(trigger),.trigger_rising(trigger_rising),
  .trig_offset(trig_offset),.sample_index(trig_index));
 pl_deep_dma dma(.clk(clk),.rst(rst),.s_data(rx_data),.s_keep(rx_keep),.s_valid(rx_valid && can_load),.s_ready(dma_ready),
  .m_awaddr(m_awaddr),.m_awlen(m_awlen),.m_awsize(m_awsize),.m_awburst(m_awburst),.m_awvalid(m_awvalid),.m_awready(m_awready),
  .m_wdata(m_wdata),.m_wstrb(m_wstrb),.m_wlast(m_wlast),.m_wvalid(m_wvalid),.m_wready(m_wready),.m_bresp(m_bresp),
  .m_bvalid(m_bvalid),.m_bready(m_bready),.s_axi_awaddr(axil_awaddr),.s_axi_awvalid(axil_awvalid),.s_axi_awready(axil_awready),
  .s_axi_wdata(axil_wdata),.s_axi_wstrb(axil_wstrb),.s_axi_wvalid(axil_wvalid),.s_axi_wready(axil_wready),.s_axi_bresp(axil_bresp),.s_axi_bvalid(axil_bvalid),
  .s_axi_bready(axil_bready),.s_axi_araddr(axil_araddr),.s_axi_arvalid(axil_arvalid),.s_axi_arready(axil_arready),
  .s_axi_rdata(axil_rdata),.s_axi_rresp(axil_rresp),.s_axi_rvalid(axil_rvalid),.s_axi_rready(axil_rready),
  .histogram_data(hist_data),.histogram_ready(hist_ready),
  .irq(irq),.write_ptr(wrptr),.ring_base(ringbase),.ring_size(ringsize));
 pl_span_raster #(.WIDTH(PHOS_WIDTH),.HEIGHT(PHOS_HEIGHT)) raster(.clk(clk),.rst(rst),.enable(raster_enable),
  .sample_valid(sample_valid),.sample_ready(raster_sample_ready),.sample_code(ordered_code),.sample_channel(sample_channel),
  .hit_valid(raster_hit_valid),.hit_ready(phos_hit_ready),.hit_x(raster_x),.hit_y(raster_y),
  .hit_mask(raster_mask),.hit_channel(raster_channel));
 pl_phosphor_hist #(.WIDTH(PHOS_WIDTH),.HEIGHT(PHOS_HEIGHT)) phos(.clk(clk),.rst(rst),
  .hit_valid(raster_enable ? raster_hit_valid : hit_valid),.hit_ready(phos_hit_ready),
  .hit_x(raster_enable ? raster_x : hit_x),.hit_y(raster_enable ? raster_y : hit_y),
  .hit_mask(raster_enable ? raster_mask : hit_mask),.channel(raster_enable ? raster_channel : channel),
  .sample_valid(sample_valid),.sample_code(ordered_code),.sample_channel(sample_channel),
  .hist_clear(hist_clear),.hist_ready(hist_ready),
  .hist_addr(histogram_selector[7:0]),.hist_channel(histogram_selector[9:8]),.hist_data(hist_data),
  .lut_rgb565(pixel_rgb565),.pixel_heat(pixel_heat),.pixel_valid(pixel_valid),
  .pixel_ready(pixel_ready),.pixel_word(pixel_word),.pixel_index(pixel_index),.decay_tick(decay_tick));
 assign capability_magic=32'h4653504c;
 assign capability_version=32'h00010000;
 assign capability_features=32'h0000001f;
endmodule
