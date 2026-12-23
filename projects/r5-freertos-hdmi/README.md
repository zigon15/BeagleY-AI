# Dual-R5F HDMI graphics and camera capture

The WKUP R5F lays out four animated plots: quadrature signals, voltage and
current on separate Y axes, an 8,192-sample transient and two low-pass
responses on a logarithmic frequency axis. The data is synthetic. Both
R5Fs run FreeRTOS, with no Linux, C75 application or hardware GPU.

The [plotting library](../../src/plot/plot.h) fits axes and labels to each canvas.
It draws filled or stepped histograms from samples or precomputed counts.
For dense traces it keeps the extrema in each pixel column, preserving
short spikes. WKUP publishes drawing commands through two cacheable DDR
slots. The MCU invalidates each slot before reading it. Ownership counters
live separately in uncached memory.

The [renderer](../../src/graphics/render.c) draws cropped, scaled and flipped images
and tracks modified spans separately for three 1080p framebuffers.
Each 16-pixel span stores a uniform RGB value or
references the original background. The MCU prefetches mixed spans and
draws anti-aliased lines using fixed-point steps and a slope lookup table.

FIFO is the default. After two initial submissions, each confirmed VSync
swap lets WKUP generate another frame. A repeated refresh keeps the
producer waiting. Mailbox mode allows replacement of a waiting frame.

The optional CSI0 path targets a Raspberry Pi Camera V2 (IMX219) at
1920×1080, 30 fps. BCDMA captures RAW10 into DDR and VPAC VISS converts
it to NV12. DSS1 scales the video underneath a transparent graphics plane.
Even at native resolution, NV12 needs 2× chroma upsampling on both axes.
The five-tap filters preserve neutral gray at each interpolation phase.
The display and RGB dashboard borrow the same [frames](../../src/media/frame.h).
Each frame carries its source ID and DMA completion timestamp. Readers can
hold an older frame while capture continues; a full pool skips conversion.
WKUP samples 8,160 pixels per new frame for the 256-bin RGB histograms
and ten seconds of channel means alongside a 960×540 camera view.
Below the preview, two plots show task and total CPU usage over ten seconds.
Each R5F samples FreeRTOS run-time counters every 200 ms. WKUP calculates
the percentages and scales each plot independently.

The MCU meters every processed live frame using luma and a 32×16 Bayer
grid. VPAC H3A can supply the grid. White balance tracks each frame while
sensor writes allow three frames for exposure changes to take effect.
Acquisition time runs from stream start to three consecutive stable samples.
The monitor distinguishes reaching the target from reaching a control limit.

VISS can correct isolated pixel defects and adjust NSF4 noise filtering
with analog gain. Both filters use TI's IMX219 tuning and start disabled.
The line scheduler accounts for the 2×2 Bayer pattern when defect correction
is enabled. Hardware tests confirmed unfiltered capture and presentation.
The new controls and filters still need board measurements.

On BeagleY-AI, the original plot-only benchmark presented all 120 frames at **60.0 fps**
from first to last confirmed swap, with zero repeats, discards or underflows.
MCU rendering and cache cleaning averaged 14.080 ms (P99 14.593 ms).
Pacing reduced mean latency from 49.962 ms to 33.320 ms, measured from
the start of signal generation to the VSync interrupt confirming presentation.
