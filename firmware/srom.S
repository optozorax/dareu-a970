.section .rodata.sensor, "a", %progbits
.global sensor_program
sensor_program:
.incbin "vendor/sensor-program.bin" // see vendor/README.md
