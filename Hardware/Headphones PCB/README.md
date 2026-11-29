# Headphone PCB – rev5.1

Design files of the ESPuino headphone PCB, revision 5.1. It adds a headphone output to the [Complete](../Complete/rev5.1) and the [mini4L](../Mini4L) and is described in detail with pictures (in German language) [here](https://forum.espuino.de/t/kopfhoererplatine-basierend-auf-ms6324-und-tda1308-bzw-lm4808m/1099).

## What's on the board

| Function | Part |
| --- | --- |
| DAC | MS6324 (I2S) |
| Headphone amplifier | LM4808M |
| Output | PJ306B 3.5 mm jack with switch contact for headphone detection |
| Connection to ESPuino | six-pin JST-PH connector (2.0 mm) |

The board is connected to the headphone connector of the Complete or the mini4L with a six-pin JST-PH cable. When headphones are plugged in, the firmware switches from the loudspeaker to the headphone output.

## Files

### `KiCad/`

| File | Content |
| --- | --- |
| `Schematics.pdf` | Schematic as PDF – start here if you just want to look at the circuit |
| `Headphone_PCB_MS6234.kicad_pro`, `.kicad_sch`, `.kicad_pcb` | KiCad project, schematic and layout |
| `Headphone_PCB_MS6234.pro`, `.sch`, `.net`, `-cache.lib` | Files of the older KiCad version the board was originally drawn with |
| `Headphone_PCB_MS6234.step` | 3D model of the assembled board |

### `JLCPCB/`

Everything needed to order the board assembled at [JLCPCB](https://jlcpcb.com):

| File | Content |
| --- | --- |
| `Headphone_PCB_MS6234.zip` | Gerber and drill files – upload this for the PCB itself |
| `bom.csv` | Bill of materials with LCSC part numbers – for the assembly service |
| `positions.csv` | Component positions (CPL) – for the assembly service |
| `designators.csv`, `netlist.ipc` | Designator list and IPC netlist (optional, for JLCPCB's checks) |

The headphone jack (U3) has no LCSC number in `bom.csv` and is soldered by hand.

JLCPCB does not stock the MS6324 (U1) as a regular part. The number given for it in `bom.csv` (`C9900074051`) was created by JLCPCB when I had the part sourced for an earlier order; it is valid and can be used, but the part may have to be sourced again before assembly. Alternatively, the MS6324 is available e.g. at [UTSOURCE](https://www.utsource.net/itm/p/11674768.html) – either solder it by hand, or send it to JLCPCB first and have it assembled as a consigned part.

## License

Like the rest of this repository, these files are published under the [GPL-3.0](../../LICENSE).
