# Rotary encoder baseplate – rev1.1

Design files of the small baseplate for the rotary encoder, revision 1.1. It connects a rotary encoder with push button to the five-pin encoder connector of the [Complete](../Complete/rev5.1) or the [mini4L](../Mini4L) via a JST-PH cable with plugs on both ends. The encoder kit is described (in German language) [here](https://forum.espuino.de/t/drehencoder-by-espuino/2414).

The board carries the three 10k pull-up resistors for CLK, DT and the switch, so no extra parts are needed on the main board.

## Connector

J1 is a five-pin JST-PH connector (2.0 mm):

| Pin | Signal |
| --- | --- |
| 1 | GND |
| 2 | 3.3 V |
| 3 | SW (push button) |
| 4 | DT |
| 5 | CLK |

## Assembly

Encoder and JST socket go on **opposite sides** of the board: the encoder on the side with the printed rectangle, the JST socket on the side with the printed outline of the socket. Each print has to be covered by its part in the end.

## Files

### `KiCad/`

| File | Content |
| --- | --- |
| `Baseplate rotary encoder.kicad_pro`, `.kicad_sch`, `.kicad_pcb` | KiCad project, schematic and layout |
| `Baseplate rotary encoder` | 3D model of the board (STEP format, without file extension) |

### `JLCPCB/`

| File | Content |
| --- | --- |
| `Baseplate_rotary_encoder.zip` | Gerber and drill files – upload this for the PCB itself |
| `bom.csv` | Bill of materials with LCSC part numbers – for the assembly service |
| `positions.csv` | Component positions (CPL) – for the assembly service |
| `designators.csv`, `netlist.ipc` | Designator list and IPC netlist (optional, for JLCPCB's checks) |

JLCPCB only assembles the three resistors. The rotary encoder (SW1) and the JST socket (J1) have no LCSC number and are soldered by hand.

## License

Like the rest of this repository, these files are published under the [GPL-3.0](../../LICENSE).
