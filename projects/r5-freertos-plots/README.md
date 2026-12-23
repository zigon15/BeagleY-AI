# FreeRTOS signal plot

The MCU R5F generates two quadrature signals, lays out a chart and renders
the command batches locally. DSS presents the three rotating buffers at
VSync. On BeagleY-AI, 120 confirmed swap intervals took 2.017 seconds
(59.5 fps) in the first benchmark after startup.
