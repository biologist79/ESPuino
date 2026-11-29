# ESPuino complete – rev5.1

Design files of the ESPuino complete PCB, revision 5.1. The board itself is described in detail (in German language) [here](https://forum.espuino.de/t/espuino-complete/3817).

The board is a 4-layer PCB designed with KiCad 10. The firmware environment for it is `complete` (settings in `src/settings-complete.h`).

## What's on the board

| Function | Part |
| --- | --- |
| Microcontroller | ESP32-WROVER-E (with PSRAM) |
| USB | USB-C, CH340C USB-to-serial for flashing and the serial log |
| Power | TPS63000 buck/boost converter (stable 3.3 V from USB or battery), SGM809 voltage supervisors (undervoltage cut-off) |
| Charging | TP5000 charger for LiPo or LiFePO4 |
| Audio | MAX98357A I2S amplifier for the loudspeaker |
| I/O | PCA9555 port expander (buttons, amp and peripheral power) |
| Storage | microSD slot |

All peripherals are connected via JST-PH connectors (2.0 mm): RFID reader, rotary encoder, Neopixel, loudspeaker, battery, power-off switch, five buttons, external charge LED, I2C extension and the [headphone PCB](../../../PCBs/Headphone%20with%20MS6324%20and%20LM4808M). Some options (e.g. LPCD support) are selected by solder jumpers.

## Files

### `KiCad/`

| File | Content |
| --- | --- |
| `Schematics_rev5.1.pdf` | Schematic as PDF – start here if you just want to look at the circuit |
| `plots/…__Assembly.pdf` | Assembly drawing (component placement) |
| `*.kicad_pro`, `*.kicad_sch`, `*.kicad_pcb` | KiCad project, schematic and layout |
| `footprints/` | Footprints for the ESPuino logo (project library, see `fp-lib-table`) |
| `3d-Model/` | 3D model of the ESP32-WROVER-E (STEP and VRML) |
| `gerber/` | Gerber files of all layers |
| `fabrication-toolkit-options.json` | Settings of the KiCad plugin "Fabrication Toolkit" that created the JLCPCB files |

### `JLCPCB/`

Everything needed to order the board fully assembled at [JLCPCB](https://jlcpcb.com):

| File | Content |
| --- | --- |
| `Complete_with_buck_boost_TP63001.zip` | Gerber and drill files – upload this for the PCB itself |
| `bom.csv` | Bill of materials with LCSC part numbers – for the assembly service |
| `positions.csv` | Component positions (CPL) – for the assembly service |
| `designators.csv`, `netlist.ipc` | Designator list and IPC netlist (optional, for JLCPCB's checks) |

Parts without an LCSC number in `bom.csv` (pin header and socket for USB and extension, test points, solder jumpers) are not assembled by JLCPCB.

## License

Like the rest of this repository, these files are published under the [GPL-3.0](../../../LICENSE).
