# FreeRTOS camera capture

The MCU R5F captures IMX219 RAW10 through CSI-2 and converts it to NV12
with VPAC VISS. A subscriber borrows each processed frame to read the
center luma sample. On BeagleY-AI, 120 ISP publication intervals took
3.999 seconds (30.0 fps), with zero capture errors or skips.
The WKUP R5F runs the console and Device Manager.
