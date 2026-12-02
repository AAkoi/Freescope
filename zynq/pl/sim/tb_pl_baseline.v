`timescale 1ns/1ps
module tb_pl_baseline;
    reg clk=0;
    always #2 clk=~clk;
    wire top_done;
    tb_pl_top integrated(clk,top_done);
    reg rx_rst=1, trig_rst=1, dma_rst=1, phos_rst=1;
    reg [63:0] lanes=0;
    reg frame_valid=0, train=0, rx_ready=0;
    reg [1:0] mode=0;
    wire [63:0] rx_data;
    wire [7:0] rx_keep;
    wire rx_valid, aligned;
    hmcad1511_rx rx(clk,rx_rst,lanes,frame_valid,mode,train,8'haa,rx_data,rx_keep,rx_valid,rx_ready,aligned);

    reg signed [7:0] sample=0;
    reg sample_valid=0;
    reg [1:0] kind=0, slope=0, width_op=0;
    wire trigger, rising;
    wire signed [31:0] offset;
    wire [15:0] sample_index;
    pl_trigger_core trig(clk,trig_rst,sample,sample_valid,slope,kind,-8'sd5,8'd5,width_op,
                         16'd4,16'd3,trigger,rising,offset,sample_index);

    reg hit_valid=0, hist_valid=0, pixel_ready=0;
    reg [8:0] hit_x=0;
    reg [7:0] code=0, hist_addr=0;
    reg [1:0] ch=0;
    wire hit_ready, hist_ready, decay, pixel_valid;
    wire [31:0] hist_data, pixel_word;
    wire [15:0] pixel_rgb;
    wire [3:0] heat;
    pl_phosphor_hist #(.WIDTH(2),.HEIGHT(8),.DECAY_DIV(400)) phos(
        .clk(clk),.rst(phos_rst),.hit_valid(hit_valid),.hit_ready(hit_ready),.hit_x(hit_x),
        .hit_y(8'd0),.hit_mask(8'h55),.channel(ch),.sample_valid(hist_valid),.sample_code(code),.sample_channel(ch),
        .hist_clear(1'b0),.hist_ready(hist_ready),.hist_addr(hist_addr),.hist_channel(ch),.hist_data(hist_data),
        .lut_rgb565(pixel_rgb),.pixel_heat(heat),.pixel_valid(pixel_valid),.pixel_ready(pixel_ready),
        .pixel_word(pixel_word),.pixel_index(),.decay_tick(decay));
    reg [7:0] lut_index=0;
    wire [15:0] lut_rgb;
    reg [15:0] reference_lut [0:255];
    pl_heat_lut lut(lut_index[7:6],lut_index[5:0],lut_rgb);

    reg [63:0] dma_data=0;
    reg [7:0] dma_keep=0;
    reg dma_valid=0;
    wire dma_ready;
    wire [31:0] awaddr, ptr, base, size;
    wire [7:0] awlen, wstrb;
    wire [2:0] awsize;
    wire [1:0] awburst;
    wire awvalid, wvalid, wlast, bready, irq;
    wire [63:0] wdata;
    reg awready=0, wready=0, bvalid=0;
    reg [1:0] bresp=0;
    reg [12:0] araddr=0;
    reg arvalid=0, rready=0;
    wire arready, rvalid;
    wire [31:0] rdata;
    pl_deep_dma #(.RING_BYTES(256),.WATERMARK_BYTES(128)) dma(
        .clk(clk),.rst(dma_rst),.s_data(dma_data),.s_keep(dma_keep),.s_valid(dma_valid),.s_ready(dma_ready),
        .m_awaddr(awaddr),.m_awlen(awlen),.m_awsize(awsize),.m_awburst(awburst),.m_awvalid(awvalid),
        .m_awready(awready),.m_wdata(wdata),.m_wstrb(wstrb),.m_wlast(wlast),.m_wvalid(wvalid),
        .m_wready(wready),.m_bresp(bresp),.m_bvalid(bvalid),.m_bready(bready),
        .s_axi_awaddr(13'b0),.s_axi_awvalid(1'b0),.s_axi_awready(),.s_axi_wdata(32'b0),.s_axi_wstrb(4'b0),
        .s_axi_wvalid(1'b0),.s_axi_wready(),.s_axi_bresp(),.s_axi_bvalid(),.s_axi_bready(1'b1),
        .s_axi_araddr(araddr),.s_axi_arvalid(arvalid),.s_axi_arready(arready),
        .s_axi_rdata(rdata),.s_axi_rresp(),.s_axi_rvalid(rvalid),.s_axi_rready(rready),
        .histogram_data(hist_data),.histogram_ready(hist_ready),
        .irq(irq),.write_ptr(ptr),.ring_base(base),.ring_size(size));

    task test_rx;
        integer fd, row, op, m, prior_mode;
        reg [63:0] raw, expected, held;
        begin
            fd=$fopen("rx_vectors.txt","r");
            if (!fd) $fatal(1,"RX vectors absent");
            prior_mode=-1;
            row=$fscanf(fd,"%d %d %h %h",m,op,raw,expected);
            while (row==4) begin
                if (prior_mode!=m) begin
                    rx_rst=1;
                    @(negedge clk);
                    rx_rst=0;
                    mode=m;
                    prior_mode=m;
                end
                frame_valid=1; lanes=raw; train=op==1;
                @(negedge clk);
                frame_valid=0;
                if (op==0) begin
                    if (!aligned || !rx_valid || rx_keep!==8'hff || rx_data!==expected)
                        $fatal(1,"RX mode %0d got %h expected %h",m,rx_data,expected);
                    held=rx_data;
                    repeat (2) begin
                        @(negedge clk);
                        if (!rx_valid || rx_data!==held) $fatal(1,"RX stalled beat changed");
                    end
                end else if (rx_valid) $fatal(1,"RX emitted a training word");
                rx_ready=1;
                @(negedge clk);
                rx_ready=0;
                row=$fscanf(fd,"%d %d %h %h",m,op,raw,expected);
            end
            $fclose(fd);
        end
    endtask

    task test_trigger;
        integer fd, row, typ, direction, op, length, i, value, flag, rise;
        reg [31:0] phase;
        reg [33:0] expected [0:255];
        begin
            fd=$fopen("trigger_vectors.txt","r");
            if (!fd) $fatal(1,"Trigger vectors absent");
            row=$fscanf(fd,"%d %d %d %d",typ,direction,op,length);
            while (row==4) begin
                trig_rst=1;
                @(negedge clk);
                trig_rst=0;
                kind=typ; slope=direction; width_op=op;
                for (i=0;i<length+16;i=i+1) begin
                    sample_valid=i<length;
                    if (sample_valid) begin
                        if ($fscanf(fd,"%d %d %d %h",value,flag,rise,phase)!=4) $fatal(1,"Bad trigger vector");
                        sample=value;
                        expected[i]={flag[0],rise[0],phase};
                    end
                    @(negedge clk);
                    if (i>=16 && (trigger!==expected[i-16][33] ||
                        (trigger && {rising,offset}!==expected[i-16][32:0])))
                        $fatal(1,"Trigger kind=%0d slope=%0d op=%0d index=%0d expected=%h got=%h",
                            typ,direction,op,i-16,expected[i-16],{trigger,rising,offset});
                end
                row=$fscanf(fd,"%d %d %d %d",typ,direction,op,length);
            end
            $fclose(fd);
        end
    endtask

    task test_phosphor_histogram;
        integer i, fd, expected_heat, expected_count, expected_other;
        reg [15:0] expected_rgb;
        begin
            fd=$fopen("phosphor_reference.txt","r");
            if (!fd || $fscanf(fd,"%d %d",expected_count,expected_other)!=2)
                $fatal(1,"Phosphor vectors absent");
            $readmemh("lut_reference.hex",reference_lut);
            for (i=0;i<256;i=i+1) begin
                lut_index=i;
                #1;
                if (lut_rgb!==reference_lut[i]) $fatal(1,"RGB565 LUT entry %0d",i);
            end
            @(negedge clk);
            phos_rst=0;
            wait(hist_ready);
            @(negedge clk);
            hist_valid=1; code=8'hff; hist_addr=8'hff;
            repeat(17) @(negedge clk);
            hist_valid=0;
            repeat(3) @(negedge clk);
            if (hist_data!==17) $fatal(1,"Histogram consecutive bin count %0d",hist_data);
            hist_valid=1; code=8'hff;
            @(negedge clk);
            code=8'h01;
            @(negedge clk);
            code=8'hff;
            @(negedge clk);
            hist_valid=0;
            repeat(4) @(negedge clk);
            if (hist_data!==expected_count) $fatal(1,"Histogram alternating bin count %0d",hist_data);
            hist_addr=8'h01;
            repeat(2) @(negedge clk);
            if (hist_data!==expected_other) $fatal(1,"Histogram second bin count %0d",hist_data);
            ch=1;
            repeat(3) @(negedge clk);
            if (hist_data!==0) $fatal(1,"Histogram channel separation");
            ch=0;
            for (i=0;i<10;i=i+1) begin
                while (!hit_ready) @(negedge clk);
                hit_valid=1;
                @(negedge clk);
                hit_valid=0;
            end
            wait(pixel_valid);
            @(negedge clk);
            if (heat!==14 || pixel_word!==0) $fatal(1,"Phosphor saturation/decay");
            repeat(4) begin
                @(negedge clk);
                if (!pixel_valid || heat!==14) $fatal(1,"Phosphor stalled pixel changed");
            end
            pixel_ready=1;
            for(i=0;i<8;i=i+1) begin
                if ($fscanf(fd,"%d %h",expected_heat,expected_rgb)!=2 ||
                    heat!==expected_heat[3:0] || pixel_rgb!==expected_rgb)
                    $fatal(1,"Phosphor slice pixel %0d",i);
                @(negedge clk);
            end
            $fclose(fd);
        end
    endtask

    task test_dma;
        integer tx, sent, received, cycle, seed, fd, i;
        reg saw_aw;
        reg [31:0] saved_ptr, expected_addr, expected_ptr;
        reg [63:0] expected_word [0:15];
        reg [7:0] expected_keep [0:15];
        begin
            fd=$fopen("dma_reference.txt","r");
            if (!fd) $fatal(1,"DMA vectors absent");
            dma_rst=0; seed=1511;
            for (tx=0;tx<4;tx=tx+1) begin
                if ($fscanf(fd,"%h %h",expected_addr,expected_ptr)!=2) $fatal(1,"Bad DMA header");
                for (i=0;i<16;i=i+1)
                    if ($fscanf(fd,"%h %h",expected_word[i],expected_keep[i])!=2) $fatal(1,"Bad DMA beat");
                sent=0; received=0; saw_aw=0; cycle=0; saved_ptr=ptr;
                while (received!=16 || !saw_aw) begin
                    dma_valid=sent<16;
                    dma_data=64'hffff000000000000 + tx*16+sent;
                    dma_keep=8'hff ^ sent;
                    awready=cycle%6==4;
                    wready=($random(seed)&3)!=0;
                    @(posedge clk);
                    if (dma_valid && dma_ready) sent=sent+1;
                    if (awvalid && awready) begin
                        if (saw_aw || awaddr!==expected_addr || awlen!==15 || awsize!==3 || awburst!==1)
                            $fatal(1,"DMA address/format transaction %0d",tx);
                        saw_aw=1;
                    end
                    if (wvalid && wready) begin
                        if (wdata!==expected_word[received] ||
                            wstrb!==expected_keep[received] || wlast!==(received==15))
                            $fatal(1,"DMA write data transaction %0d beat %0d",tx,received);
                        received=received+1;
                    end
                    @(negedge clk);
                    cycle=cycle+1;
                end
                dma_valid=0;
                repeat(6) @(negedge clk);
                if (ptr!==saved_ptr || dma_ready || !bready) $fatal(1,"DMA committed before response");
                bvalid=1; bresp=tx==3 ? 2'b10 : 2'b00;
                @(negedge clk);
                if (ptr!==expected_ptr || !irq) $fatal(1,"DMA post-response pointer or IRQ");
                bvalid=0;
            end
            araddr=0; arvalid=1;
            @(negedge clk);
            arvalid=0;
            repeat(3) begin
                if (!rvalid || rdata!==32'h4653504c) $fatal(1,"DMA AXI-Lite magic");
                @(negedge clk);
            end
            rready=1;
            $fclose(fd);
        end
    endtask

    initial begin
        repeat(3) @(negedge clk);
        test_rx();
        test_trigger();
        test_phosphor_histogram();
        test_dma();
        wait(top_done);
        $display("PASS tb_pl_baseline");
        $finish;
    end
    initial begin
        #100000;
        $fatal(1,"Testbench timeout");
    end
endmodule

module tb_pl_top(input wire clk,output reg done=0);
    reg rst=1, adc_valid=0;
    reg [63:0] lanes=64'h9696969696969696;
    wire adc_ready, hist_ready;
    reg [12:0] araddr=0;
    reg arvalid=0, rready=0;
    wire arready, rvalid;
    wire [31:0] rdata;
    wire [1:0] rresp;
    freescope_pl_top #(.PHOS_WIDTH(2),.PHOS_HEIGHT(8)) dut(
        .clk(clk),.rst(rst),.adc_lane_words(lanes),.adc_frame_valid(adc_valid),.adc_mode(2'd0),
        .adc_train(1'b0),.adc_lane_invert(8'b0),.adc_twos_complement(1'b1),
        .adc_ready(adc_ready),.acquisition_channel(2'd2),
        .trig_slope(2'b0),.trig_kind(2'b0),.trig_level(8'b0),
        .trig_hysteresis(8'b0),.trig_width_op(2'b0),.trig_width(16'b0),.trig_holdoff(16'b0),
        .raster_enable(1'b1),.hit_valid(1'b0),.hit_x(9'b0),.hit_y(8'b0),.hit_mask(8'b0),.channel(2'b0),
        .hist_clear(1'b0),.hist_ready(hist_ready),.pixel_ready(1'b1),
        .m_awready(1'b1),.m_wready(1'b1),.m_bresp(2'b0),.m_bvalid(1'b0),
        .axil_awaddr(13'b0),.axil_awvalid(1'b0),.axil_wdata(32'b0),.axil_wstrb(4'b0),
        .axil_wvalid(1'b0),.axil_bready(1'b1),
        .axil_araddr(araddr),.axil_arvalid(arvalid),.axil_arready(arready),
        .axil_rdata(rdata),.axil_rresp(rresp),.axil_rvalid(rvalid),.axil_rready(rready));

    task read_register;
        input [12:0] address;
        input [31:0] expected;
        begin
            while (!arready) @(negedge clk);
            araddr=address;
            arvalid=1;
            @(negedge clk);
            arvalid=0;
            araddr=13'h1ffc;
            while (!rvalid) @(negedge clk);
            repeat (3) begin
                if (!rvalid || rresp!==0 || rdata!==expected)
                    $fatal(1,"Top AXI-Lite address %h expected %h got %h",address,expected,rdata);
                @(negedge clk);
            end
            rready=1;
            @(negedge clk);
            rready=0;
        end
    endtask

    integer i;
    initial begin
        repeat(3) @(negedge clk);
        rst=0;
        read_register(13'h0000,32'h4653504c);
        read_register(13'h0004,32'h00010000);
        read_register(13'h0008,32'h0000001f);
        wait(hist_ready);
        @(negedge clk);
        for(i=0;i<17;i=i+1) begin
            while (!adc_ready) @(negedge clk);
            adc_valid=1;
            @(negedge clk);
            adc_valid=0;
        end
        repeat(8) @(negedge clk);
        read_register(13'h1858,32'd32);
        read_register(13'h1058,32'd0);
        read_register(13'h1a58,32'd0);
        done=1;
    end
endmodule
