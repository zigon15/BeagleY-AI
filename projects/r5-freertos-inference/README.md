# Headless FreeRTOS inference

The signed application contains the DeepLab network and its tensor
descriptor. WKUP publishes these assets to the C75, which runs the
network on the MMA and checks the resulting labels against a reference
checksum. The benchmark times ten TIDL calls including cache maintenance
after one warmup. On BeagleY-AI all ten checks passed in 193.492 ms
of timed inference. This image boots only WKUP and the C75.
