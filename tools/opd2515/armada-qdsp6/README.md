# AudioReach in the OPD2515 companion modules

These four unchanged patches come from
[Armada's Linux 7.4 series](https://github.com/armada-os/armada/tree/5fe5bafb3743eef51ed72998622ef484412b497c/packages/kernel/patches).
Apply them in series order to the private build directory. Do not also
apply them to the kernel source. 0612 and 0613 are the MI2S prerequisite
for 0530. 0529 propagates DSP open failures. 0530 releases open graphs at
suspend, restores playback before the port, and defers capture until prepare.
The OPD2515 card participates in ASoC PM only in normal card mode.

The board patch still supplies the secondary MI2S slot width, gain,
feedback and NXP calibration. Do not apply the 0534 probe loop here.
The APR receive callback is installed after probe on this kernel.
These changes need suspend tests with playback active and idle on OPD2515.
