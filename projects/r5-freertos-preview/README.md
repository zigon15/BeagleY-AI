# Direct camera preview

DSS scales the latest IMX219 NV12 frame directly from the ISP buffer and
drives the HDMI bridge with its graphics plane disabled. The MCU R5F
retains each active buffer until the next address takes effect at VSync.
On BeagleY-AI, 120 distinct camera presentation intervals took 4.000 seconds
from the first confirmed VSync to the last, with zero underflows.
