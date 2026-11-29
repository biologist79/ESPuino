# ESPuino mini4L – rev3.1

Design files of the ESPuino mini4L carrier board, revision 3.1. The mini4L is the predecessor of the [Complete](../Complete/rev5.1). It is described in detail (in German language) [here](https://forum.espuino.de/t/espuino-mini-4layer/1661).

> [!WARNING]
> **The JLCPCB files have not been checked again before publishing.** They may contain errors – in particular, parts may be rotated wrongly in `positions.csv`. Before ordering, check every part in JLCPCB's placement preview against the KiCad layout and the assembly markings, and check `bom.csv` against the schematic. Order a small batch first.

The board is a 4-layer PCB. Unlike the Complete, it does not carry the ESP32 itself: an ESP32 develboard (the D32 Pro-style board with LiFePO4 charger, described [here](https://forum.espuino.de/t/esp32-develboard-d32-pro-lifepo4/1109)) is plugged onto the two 16-pin rows. That develboard also provides USB, the charger and the 3.3 V regulator (an LDO). The firmware environment for this combination is `lolin_d32_pro_sdmmc_pe` (settings in `src/settings-lolin_d32_pro_sdmmc_pe.h`).

## What's on the board

| Function | Part |
| --- | --- |
| Microcontroller | none – D32 Pro develboard plugged in (J5, J16) |
| Audio | MAX98357A I2S amplifier on board, optional second MAX98357A breakout on J1 (stereo) |
| I/O | PCA9555 port expander (buttons, amp and peripheral power) |
| Power switching | AO3401A P-MOSFET to switch off the peripherals |
| Storage | microSD slot (SD-MMC, 1-bit) |
| Reset | push button on board, plus connector J11 |

All peripherals are connected via JST-PH connectors (2.0 mm): RFID reader, rotary encoder, Neopixel, loudspeaker, five buttons, I2C and the headphone PCB. A 2×8 header (J3) brings out further signals.

Some options are set by solder jumpers and resistors (see the notes in the schematic):

- **JP7** selects what the on-board amplifier plays: closed = left channel only (stereo together with the external MAX98357A on J1), open = left + right mixed (mono).
- **R13/R14** set the gain of the on-board amplifier (default: R13 = 100k, no R14 → +3 dB), **R7/R8** that of the external one.
- **JP1** selects the supply of the RFID reader.

## Files

### `KiCad/`

| File | Content |
| --- | --- |
| `Schematics_rev3_1.pdf` | Schematic as PDF – start here if you just want to look at the circuit |
| `mini4L.kicad_pro`, `.kicad_sch`, `.kicad_pcb` | KiCad project, schematic and layout |
| `mini4L.pro`, `.sch`, `.net`, `mini4L-cache.lib` | Files of the older KiCad version the board was originally drawn with |
| `mini4L.step` | 3D model of the assembled board |

### `JLCPCB/`

Everything needed to order the board assembled at [JLCPCB](https://jlcpcb.com) – **see the warning above**:

| File | Content |
| --- | --- |
| `mini4L.zip` | Gerber and drill files – upload this for the PCB itself |
| `bom.csv` | Bill of materials with LCSC part numbers – for the assembly service |
| `positions.csv` | Component positions (CPL) – for the assembly service |
| `designators.csv`, `netlist.ipc` | Designator list and IPC netlist (optional, for JLCPCB's checks) |

Parts without an LCSC number in `bom.csv` are not assembled by JLCPCB and have to be soldered by hand: the two 16-pin rows for the develboard (J5, J16 – use sockets), the 2×8 socket J3 and the header J1 for the external amplifier. The develboard itself is not part of these files.

## License

Like the rest of this repository, these files are published under the [GPL-3.0](../../LICENSE).
