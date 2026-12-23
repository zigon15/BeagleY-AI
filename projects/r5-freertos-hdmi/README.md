# FreeRTOS HDMI graphics, camera capture and vision

The WKUP R5F lays out four animated plots: quadrature signals, voltage and
current on separate Y axes, an 8,192-sample transient and two low-pass
responses on a logarithmic frequency axis. The data is synthetic. Both
R5Fs and the first C75 run FreeRTOS. The A53 cluster and GPU stay off.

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

The segmentation and pose dashboards show the exact camera capture used
for each result. The C75 retains the NV12 frame through
[TIDL inference](../../src/inference/network.c). The display takes its own
reference before acknowledging the graphics commands and releases the old
frame at VSync. Eight NV12 slots let capture continue during a slow inference.

DeepLab takes 512×512 planar RGB. The C75 counts each class as it colors
the 128×128 mask. The dashboard ranks the ten largest classes by mask
pixel count, using the same colors for the bars and the mask.
The renderer maps the labels back to the full camera field using pixel
centers. Pose estimation uses a 640×360 image with bottom padding.
The same [coordinate transform](../../src/media/transform.h)
maps its boxes, joints and projected axes onto the dashboard and fullscreen view.

WKUP reads the second FAT32 partition with FreeRTOS+FAT. DeepLab and
YOLOX Nano share `models.bin`. Each additional network has separate
weights, tensor descriptors and reference input. The signed application
pins their SHA-256 digests. WKUP caches verified assets in DDR, and the
C75 uses a writable copy of one network at a time.

YOLOX Tiny detects faces. RegNetX ranks 1,000 ImageNet classes in the
center crop. Human pose estimates 17 joints per person and follows the
leading person's left wrist. Tracking associates YOLOX Nano detections
between frames and counts directional crossings. FastDepth displays
relative depth. The 6D pose view projects YCB-V objects using the training
camera's intrinsics by default; physical measurements require calibration.
All seven networks matched TI's reference outputs in PC emulation and
passed ten reference checks each on the board. These checks use fixed
inputs and do not measure accuracy on live camera images.

The YOLOX Nano Lite dashboard pairs the live view with a 960×540 snapshot
of the frame that produced the boxes. The C75 converts eight pixels at a
time and BCDMA copies the snapshot into the back buffer. The right side
shows the current frame's ten highest-scoring COCO classes, processing
time and CPU usage. Each class contributes its strongest prediction at
or above 1%. The chart uses a fixed 0–100% scale. The independent box
threshold defaults to 50% and limits the overlay to 16 boxes.

The [DMA queue](../../src/core/dma/transfer.h) can overlap a strided image
copy with drawing elsewhere on the surface. Completion precedes the next
overlapping draw and the batch acknowledgement. A timeout holds both
buffers until reset. By default, DSS scales fullscreen 960×540 RGB snapshots
to 1080p and holds each snapshot until its replacement reaches VSync.
The MCU draws annotations on a separate transparent plane.

On BeagleY-AI, the YOLOX Nano dashboard averaged **7.135 ms** for rendering
and cache cleaning with DMA, versus 23.613 ms with CPU copies. In separate
120-frame windows, the first and last confirmed swaps gave 60.0 and 42.2
fps respectively. A full 1080p
32-bit copy took 18.549 ms with BCDMA and 132.660 ms on the MCU, median
of three from submission to completion including cache maintenance.

Live results measured over 120 publication intervals per dashboard:

| Scene | Results/s | Mean capture DMA interrupt to result |
| --- | ---: | ---: |
| Segmentation | 30.0 | 38.15 ms |
| Object detection | 30.0 | 21.67 ms |
| Tracking | 30.0 | 21.48 ms |
| Faces | 30.0 | 24.75 ms |
| Classification | 30.1 | 21.13 ms |
| Human pose | 12.5 | 99.69 ms |
| Relative depth | 30.0 | 25.65 ms |
| 6D object pose | 15.5 | 84.69 ms |

Shortening the IMX219 frame from 1,763 to 1,112 lines yielded 47.5 fps at
1080p in a separate test. The C75 produced 32.5 masks/s and skipped 54
source frames over 120 mask intervals. The normal 30 fps timing also
allows longer exposures in low light.

The MCU meters every processed live frame using luma and a 32×16 Bayer
grid. VPAC H3A can supply the grid. White balance tracks each frame while
sensor writes allow three frames for exposure changes to take effect.
Acquisition time runs from stream start to three consecutive stable samples.
The monitor distinguishes reaching the target from reaching a control limit.

Live capture defaults to automatic defect correction. The NSF4 noise
filter starts disabled. Sensor bars bypass both. High defect sensitivity uses
TI's IMX219 curve. Medium and low multiply its thresholds and slopes by 4
and 16 respectively. Automatic sensitivity drops at 2× and 8× analog gain
with ⅛× hysteresis as gain falls.
Changing the filter path reopens the VISS handle to refresh line timing.
Sensitivity, noise strength and white balance can change between frames
without reopening it. NSF4 applies white balance when enabled; otherwise RAWFE applies it.
Filtered output and live switching still need board verification.

DSS1 now preloads both planes to their high thresholds and starts refilling
at 75% capacity. With underrun and sync-loss interrupts enabled, DeepLab
went from 514 underruns in 5,840 refreshes to zero in 13,579 refreshes.
Hardware signatures over four fixed plot regions showed no one-frame
reversals in the second run. A separate 120-frame DeepLab window presented
at **60.0 fps** from first to last confirmed swap, with no repeats or discards.
