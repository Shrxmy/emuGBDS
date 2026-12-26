# Compatibility

<!-- Written by tools/compatibility.py from tests/compatibility.json. Do not edit here. -->

What was tested, on which build, and what was not. [TESTING.md](TESTING.md) says how to add a game.
"0.5.1 emulation" is the 0.5.1 source with the script runner added, which 0.5.1 itself does not have.

| Status | Meaning |
| --- | --- |
| Verified | A person finished it without a problem that matters; for a test ROM, every result it judges passes. |
| Playable | A person played it for hours, saved and came back, and nothing stopped them. |
| In-game | A new game reaches the part the player controls, and it reacts as it should. Nobody checked the rest. |
| Boots | It shows its title, menus or story, but nothing past that was checked. |
| Broken | It stops, hangs or is unusable before or soon after its title. |
| Untested | Nobody recorded a test. True of every game that is not listed. |

## Games

| Title | System | Status | Build | Evidence | Limits |
| --- | --- | --- | --- | --- | --- |
| Fire Emblem | GBA | In-game | 0.6.0 in development (2026-12-27) | Script: new game, settings, all of Lyn's prologue (two fights with the right damage shown, an item, the gate), saving in the game, console off and on, chapter 1 from that save. | The prologue and the start of chapter 1 only. Later chapters, link play and sound were not checked. |
| Fire Emblem: Shadow Dragon | DS | In-game | 0.6.0 in development (2026-12-27) | Script: new game, prologue 1, moving Marth, ending turns, suspending, console off and on, resuming the map. Then with the pen only: moving, waiting, and a fight won with the damage the forecast shows. | Four turns and one fight of the first map. Chapter saves, wireless and sound were not checked. |
| Pokemon Black | DS | In-game | 0.6.0 in development (2026-12-27) | Script: new game, the 3D town and room, choosing Tepig, the first two battles won, a save from the touch menu, console off and on, Continue, walking in the room. | The first room only. Walking outside, wireless and sound were not checked. The fights turn on the console's timing, so a timing fix can change how they go. |
| Pokemon Emerald | GBA | In-game | 0.5.1 emulation (2026-12-27) | Script: new game, name, the truck, the new house, walking, saving in the game, console off and on, Continue. | The first minutes only. Battles, the clock's events, link play and sound were not checked. |
| Shin Megami Tensei: Devil Survivor | DS | In-game | 0.5.1 emulation (2026-12-27) | Script: new game, names, story and a choice, the mail, picking places and actions on the map. | No battle was reached, which is most of the game. Saving in the game, touch control and sound were not checked. |

## Hardware test ROMs

| Title | System | Status | Build | Evidence | Limits |
| --- | --- | --- | --- | --- | --- |
| armwrestler (GBA, fixed) | GBA | Verified | 0.5.1 emulation (2026-12-27) | Script: all 8 result pages (ARM and Thumb ALU, load/store, block transfer) say OK on every line. | Instruction results only, not their timing. |
| rockwrestler | DS | Verified | 0.6.0 in development (2026-12-27) | Script: all 23 tests that judge themselves (ARMv4, ARMv5, IPC, math unit, WRAM, VRAM, TCM) say OK. | Its two initial-state pages only list values. The TCM places and sizes, IPC and interrupt values are what the hardware documentation says or plain zeros; nobody compared the rest, such as the ITCM enable bit (CP15 control 52078h), with a console. The ROM calls itself unfinished. |

The jsmolka GBA test ROMs are checked by `tools/accuracy-test.py` against `tests/accuracy-expected.txt`.
