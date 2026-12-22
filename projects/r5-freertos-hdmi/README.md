# Dual-R5F HDMI plotting

The WKUP R5F lays out four animated plots: quadrature signals, voltage and
current on separate Y axes, an 8,192-sample transient and two low-pass
responses on a logarithmic frequency axis. The data is synthetic. Both
R5Fs run FreeRTOS, with no Linux, C75 application or hardware GPU.

The [plotting library](src/app/plot.h) fits axes and labels to each canvas.
For dense traces it keeps the extrema in each pixel column, preserving
short spikes. WKUP publishes drawing commands through two cacheable DDR
slots. The MCU invalidates each slot before reading it. Ownership counters
live separately in uncached memory.

The [renderer](src/mcu/render.c) tracks modified spans separately for three
1080p framebuffers. Each 16-pixel span stores a uniform RGB value or
references the original background. The MCU prefetches mixed spans and
draws anti-aliased lines using fixed-point steps and a slope lookup table.

FIFO is the default. After two initial submissions, each confirmed VSync
swap lets WKUP generate another frame. A repeated refresh keeps the
producer waiting. Mailbox mode allows replacement of a waiting frame.

On BeagleY-AI, VSync-paced FIFO presented all 120 frames at **60.0 fps**
from first to last confirmed swap, with zero repeats, discards or underflows.
MCU rendering and cache cleaning averaged 14.080 ms (P99 14.593 ms).
Pacing reduced mean latency from 49.962 ms to 33.320 ms, measured from
the start of signal generation to the VSync interrupt confirming presentation.
