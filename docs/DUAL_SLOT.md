# DS Card and GBA Cartridge Together

File > Cartridge slots. How it behaves:

- The window holds the cartridges for the next start. A running game keeps its own.
- The GBA cartridge is remembered per DS game when you insert it beside the card, or start the two from this
  window. Ejecting it ends the pairing. Changing the DS card brings that card's own cartridge, or none.
- Opening a DS game puts its remembered cartridge in and says so. If it cannot go in, the game starts without it.
- Each ROM saves to its own `.sav`. A pair with one `.sav` (`Game.nds`, `Game.gba`) is refused.
  Opening either ROM alone keeps in-game saves in memory only. Rename one ROM before playing.
  Back up the shared save first and keep its name matched to the game that created it.
- "Start GBA game" in the DS menu ends the DS side after its saves are written. The game then has the settings,
  playing time and states it has when opened directly. Restart goes back to the DS menu.

## Tested

2026-12-27, 0.6.0 in development, on copies of the ROMs, saves and system files.

| What | How | Result |
| --- | --- | --- |
| Slots window, pairings, refusals, saves, settings after the switch | `ui_workflows`, with made-up ROMs and a stand-in for the firmware | passes |
| Real DS menu with a card and a cartridge, only a cartridge, and nothing | headless script | the menu shows the right entries |
| Real DS menu to Pokemon Emerald (with Shadow Dragon in Slot-1) and to Fire Emblem | headless script | both reach their intros; Fire Emblem writes the same save as when opened directly |
| Pokemon Black with Emerald in Slot-2, Shadow Dragon with Fire Emblem | their scripts in `tests/gameplay` | every picture as without a cartridge, GBA save unchanged |
| Pal Park: Pokemon Platinum with Emerald in Slot-2 | headless script; the games' own saves, edited to skip the story (see below) | six Pokemon move, are caught, and are in the PC after a restart; Emerald loads its save without them |

Pal Park opens after Platinum's main story, and no save that far was at hand. Two new saves were edited: in Platinum the
National Pokedex, one Pokemon and a start inside Pal Park; in Emerald six Pokemon in the first box. From the "Migrate
from Emerald" menu on, everything was done by the two unchanged games.

## Not Tested

- **Pal Park with a save played that far**, with other pairs of games, and the one-day wait before a second migration.
- **Cartridge bonuses** (dual-slot encounters and the like): none of the DS games at hand is known to have one. The runs
  above only show that a cartridge does no harm.
- EEPROM saves are not visible to DS games here, and rumble, Memory Expansion and other Slot-2 devices do not exist.
- The real firmware inside the app's window, sound across the switch, and a second window with the same pair.

## DS Download Play

Not supported yet. Sources: GBATEK "DS Wifi Nintendo DS Download Play", and running the firmware.

What is there: the DS menu starts with no card, its Download Play screen opens and searches, and local wireless
already carries beacons and the host-command and reply exchange between windows, which the transfer uses too.

What is not known: whether a transfer works. It was not tried, for want of a game known to offer one. Pokemon Black has
two child programs in its file system, but nobody checked what they are for.

What is left:

1. Get a game with single-card multiplayer. Start it in one window and the DS menu in another.
2. Follow the exchange: beacon with icon, joining, names, the signed header, data packets, the final reply. The client
   has little time to answer each packet, so the two windows' timing is the likeliest thing to need work.
3. Check the restart into the downloaded program: it runs from RAM with no card, and finds the host's details there.
4. Decide what a restart and a save state mean for a console whose game came over the air.

The original firmware checks the game's signature itself, so an unchanged retail game needs nothing from the
emulator. Getting unsigned programs past that check is not a goal. Without firmware files there is no client.

## Provenance

Sources: GBATEK (cartridge headers, Slot-2, Download Play) and this repository. Copied code: none.
