set root [file normalize [file join [file dirname [info script]] .. .. ..]]
set pl [file join $root zynq pl]
file mkdir [file join $pl build ooc]
cd [file join $pl build ooc]
set_param general.maxThreads 1
read_verilog [file join $pl rtl hmcad1511_rx.v]
read_verilog [file join $pl rtl pl_trigger_core.v]
read_verilog [file join $pl rtl pl_deep_dma.v]
read_verilog [file join $pl rtl pl_phosphor_hist.v]
read_verilog [file join $pl rtl pl_heat_lut.v]
read_verilog [file join $pl rtl pl_span_raster.v]
read_verilog [file join $pl rtl freescope_pl_top.v]
read_xdc [file join $pl constraints ooc_clocks.xdc]
synth_design -top freescope_pl_top -part xc7z020clg400-2 -mode out_of_context -flatten_hierarchy rebuilt
report_utilization -file [file join $pl build ooc_utilization.rpt]
report_timing_summary -file [file join $pl build ooc_timing.rpt] -max_paths 10
write_checkpoint -force [file join $pl build freescope_pl_ooc.dcp]
exit
