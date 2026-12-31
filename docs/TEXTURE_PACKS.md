# DS Texture Packs

emuGBDS can show your own pictures in place of the textures of a DS game's 3D graphics. 2D backgrounds and sprites are not textures and stay
as they are.

## Making One

1. Switch on **Settings > Video > Dump 3D textures** and play. Every texture the game shows is written once to
   `textures/<game code>/dump/<hash>.png` beside `emugbds.exe`. Switch it off again afterwards: a game that plays films on a 3D surface fills
   the folder quickly.
2. Copy the ones you want to change to `textures/<game code>/`, **keep their names**, and repaint them.
3. Switch on **Custom 3D texture packs**. The files are looked for when a game starts or a video setting changes, so switch it off and on to see
   new ones. A game can have its own choice under **Settings > This game**.

The game code is the four characters in the ROM's header, which **Properties** shows, such as `IRBO`. Anything in it but letters and digits is written `_`.

## Files

- **PNG** (any color type) or **BMP**. If both are there, the PNG is used. Only an alpha channel makes parts transparent; most BMP files have none.
- Up to 4096x4096 pixels. The size does not have to be a multiple of the original's: the picture is stretched over the same area, and smoothed.
- Replacements follow the texture's own rules for repeating and mirroring, and are lit, colored and fogged like it.
- Half-transparent pixels work where the original's format has them (A3I5 and A5I3). Elsewhere they are cut out: alpha 128 and up is solid,
  below is a hole. A polygon that is translucent as a whole stays so.
- A file that cannot be read is skipped. One game's pack may take 1 GiB once decoded; what comes after that is not loaded.

## The Hash

The file name is a 64-bit FNV-1a hash (offset basis `CBF29CE484222325`, prime `100000001B3`), 16 hexadecimal digits, over these bytes. It does not
depend on where the texture is in video memory. Numbers of two bytes have the low byte first.

1. The format (1 byte: 1 A3I5, 2 four colors, 3 sixteen, 4 256, 5 compressed, 6 A5I3, 7 direct), the width and the height in texels (2 bytes each),
   and 1 if color 0 is transparent, otherwise 0 (1 byte; always 0 for formats 1 and 5 to 7).
2. For all formats but 5: the texel data. Then, but for format 7, the colors that the texels use, in palette order, 2 bytes each. A transparent color 0
   is left out.
3. For format 5, for each 4x4 block: its 4 bytes of texels, its mode (1 byte, 0-3), and its colors, 2 bytes each: three in mode 0, four in mode 2,
   two in modes 1 and 3.

A texture with several palettes has a hash for each, and an animated one for each picture.

## Provenance

Sources: GBATEK ("DS 3D Texture Formats", "DS 3D Texture Attributes") and the published FNV-1a definition. Copied code: none. PNG and BMP files are
read and written by SDL3, which is linked in already.
