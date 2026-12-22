# Shared native-raster transmitter, using the hdl-util packet modules from NESTang.
set video [file dirname [info script]]
foreach unit {packet_picker packet_assembler audio_clock_regeneration_packet
              audio_sample_packet audio_info_frame auxiliary_video_information_info_frame
              source_product_description_info_frame tmds_channel} {
    add_file -type verilog $video/hdmi/$unit.sv
}
add_file -type verilog $video/gw_hdmi_tx.sv
add_file -type verilog $video/tl_hdmi_inputs.sv
