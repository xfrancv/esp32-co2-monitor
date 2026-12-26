# ESP32-C3 based CO2 monitor

This repo describes a simple puchometer based on the ESP32-C3-Zero that measures and displays amount of CO2 in the air.

<!-- ![Main page](./doc/main_page.png)-->
## List of components
- [ESP32-C3-Zero](doc/esp32-c3-zero.md)
- [SCD41](doc/scd41.md) - CO2, temperature, and humidity sensor
- [OLED display SH1106 OLED 1.3″ 128×64 I²C](./doc/dsh.772-316.2.pdf)
- LED 5x
- Resistor 3k 5x

The circuit diagram is [here](obsidian://open?vault=esp32-puchometer&file=doc%2FCO2-monitor.png).

## Code
To program the ESP32, do the following:
1. Open the [source code](code/code.ino) in an editor.
2. Compile and upload the code to the ESP32.

Steps 1 and 2 can be conveniently accomplished in the [Arduino IDE](https://docs.arduino.cc/software/ide/).

