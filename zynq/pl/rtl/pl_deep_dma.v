`timescale 1ns/1ps
module pl_deep_dma #(
 parameter ADDR_WIDTH=32, parameter DATA_WIDTH=64, parameter BURST_LEN=16,
 parameter BASE_ADDR=32'h12000000, parameter RING_BYTES=32'h06000000,
 parameter WATERMARK_BYTES=32'h04000000
)(input wire clk,input wire rst,
 input wire [63:0] s_data,input wire [7:0] s_keep,input wire s_valid,output wire s_ready,
 output reg [ADDR_WIDTH-1:0] m_awaddr,output reg [7:0] m_awlen,output wire [2:0] m_awsize,
 output wire [1:0] m_awburst,output reg m_awvalid,input wire m_awready,
 output reg [DATA_WIDTH-1:0] m_wdata,output reg [DATA_WIDTH/8-1:0] m_wstrb,
 output reg m_wlast,output reg m_wvalid,input wire m_wready,
 input wire [1:0] m_bresp,input wire m_bvalid,output reg m_bready,
 input wire [12:0] s_axi_awaddr,input wire s_axi_awvalid,output wire s_axi_awready,
 input wire [31:0] s_axi_wdata,input wire [3:0] s_axi_wstrb,input wire s_axi_wvalid,output wire s_axi_wready,
 output reg [1:0] s_axi_bresp,output reg s_axi_bvalid,input wire s_axi_bready,
 input wire [12:0] s_axi_araddr,input wire s_axi_arvalid,output wire s_axi_arready,
 output reg [31:0] s_axi_rdata,output reg [1:0] s_axi_rresp,output reg s_axi_rvalid,input wire s_axi_rready,
 input wire [31:0] histogram_data,input wire histogram_ready,
 output reg irq,output reg [31:0] write_ptr,output reg [31:0] ring_base,output reg [31:0] ring_size
);
 assign m_awsize=3'd3;assign m_awburst=2'b01;
 localparam BURST_BYTES=BURST_LEN*8;
 reg [$clog2(BURST_LEN+1)-1:0] beat;
 reg bank_select;
 reg active;
 reg [12:0] csr_aw;
 reg have_aw;
 reg have_w;
 reg [31:0] csr_w;
 reg [3:0] csr_strb;
 reg [1:0] histogram_read_delay;
 wire [31:0] next_ptr=write_ptr+BURST_BYTES;
 wire [31:0] bank_base=bank_select ? ring_base+ring_size : ring_base;
 wire config_write=have_aw && have_w;
 assign s_ready=!rst && !config_write && beat < BURST_LEN && (!m_wvalid || m_wready);
 assign s_axi_awready=!have_aw && !s_axi_bvalid;
 assign s_axi_wready=!have_w && !s_axi_bvalid;
 assign s_axi_arready=!s_axi_rvalid && histogram_read_delay==0;
 always @(posedge clk) begin
  if(rst) begin
   m_awaddr<=BASE_ADDR;m_awlen<=BURST_LEN-1;m_awvalid<=0;m_wvalid<=0;m_wlast<=0;m_wdata<=0;m_wstrb<=0;m_bready<=0;
   write_ptr<=0;ring_base<=BASE_ADDR;ring_size<=RING_BYTES;irq<=0;beat<=0;bank_select<=0;
   active<=0;have_aw<=0;have_w<=0;csr_aw<=0;csr_w<=0;csr_strb<=0;
   s_axi_bresp<=0;s_axi_bvalid<=0;s_axi_rdata<=0;s_axi_rresp<=0;s_axi_rvalid<=0;
   histogram_read_delay<=0;
  end else begin
   irq<=0;
   if(m_awvalid&&m_awready) m_awvalid<=0;
   if(m_wvalid&&m_wready) begin
    m_wvalid<=0;
    if(m_wlast) m_bready<=1;
   end
   if(s_valid && s_ready) begin
    if(!active) begin
     m_awaddr<=bank_base+write_ptr;
     m_awvalid<=1;
     active<=1;
    end
    m_wvalid<=1;
    m_wdata<=s_data;m_wstrb<=s_keep;m_wlast<=(beat==BURST_LEN-1);
    beat<=beat+1'b1;
   end
   if(m_bvalid && m_bready) begin
    m_bready<=0;
    active<=0;
    beat<=0;
    if(m_bresp!=0) irq<=1;
    else if(next_ptr>=ring_size) begin
     write_ptr<=0;
     bank_select<=~bank_select;
     irq<=1;
    end else begin
     write_ptr<=next_ptr;
     if(write_ptr<WATERMARK_BYTES && next_ptr>=WATERMARK_BYTES) irq<=1;
    end
   end
   if(s_axi_awvalid&&s_axi_awready) begin csr_aw<=s_axi_awaddr;have_aw<=1;end
   if(s_axi_wvalid&&s_axi_wready) begin csr_w<=s_axi_wdata;csr_strb<=s_axi_wstrb;have_w<=1;end
   if(config_write) begin
    have_aw<=0;have_w<=0;s_axi_bvalid<=1;s_axi_bresp<=2'b10;
    if(!active && csr_strb==4'hf && csr_aw[1:0]==0 && (csr_w & (BURST_BYTES-1))==0) begin
     case(csr_aw)
      13'h00c: if ({1'b0,csr_w}+({1'b0,ring_size}<<1)<=33'h100000000) begin
       ring_base<=csr_w;write_ptr<=0;bank_select<=0;s_axi_bresp<=0;
      end
      13'h010: if (csr_w>=BURST_BYTES && csr_w<=32'h7fffffff &&
                 {1'b0,ring_base}+({1'b0,csr_w}<<1)<=33'h100000000) begin
       ring_size<=csr_w;write_ptr<=0;bank_select<=0;s_axi_bresp<=0;
      end
      default: ;
     endcase
    end
   end
   if(s_axi_bvalid&&s_axi_bready)s_axi_bvalid<=0;
   if(histogram_read_delay!=0) begin
    histogram_read_delay<=histogram_read_delay-1'b1;
    if(histogram_read_delay==1) begin
     s_axi_rvalid<=1;s_axi_rresp<=0;s_axi_rdata<=histogram_data;
    end
   end
   if(s_axi_arvalid&&s_axi_arready) begin
    s_axi_rvalid<=1;s_axi_rresp<=0;
    if(s_axi_araddr[12] && s_axi_araddr[1:0]==0 && histogram_ready) begin
     s_axi_rvalid<=0;
     histogram_read_delay<=2;
    end else begin
     case(s_axi_araddr)
      12'h000:s_axi_rdata<=32'h4653504c;
      12'h004:s_axi_rdata<=32'h00010000;
      12'h008:s_axi_rdata<=32'h0000001f;
      12'h00c:s_axi_rdata<=ring_base;
      12'h010:s_axi_rdata<=ring_size;
      12'h014:s_axi_rdata<=write_ptr;
      12'h018:s_axi_rdata<={31'b0,bank_select};
      12'h01c:s_axi_rdata<={31'b0,histogram_ready};
      default:begin s_axi_rdata<=0;s_axi_rresp<=2'b10;end
     endcase
    end
   end
   if(s_axi_rvalid&&s_axi_rready)s_axi_rvalid<=0;
  end
 end
endmodule
