Detailed WorldMap: lands of other mods
Every .ini here tells of one or more world spaces; those whose mod is not installed are left out.
After a change the world is made anew by itself at the next start of the game.

[Any name]
Plugin = Falskaar.esm        the plugin the world space is in
World  = A1CF42              its form there (hexadecimal, without the load order's two first digits)
Cells  = -24, -31, 23, 3     which of its cells are taken: west, south, east, north
At     = 103, 14             where its south-west cell lies on the common map, in cells (Skyrim: -57, -43 to 61, 50)
                             without this line: a realm of its own, a map by itself while you are in it
Not needed:
Small  = 1                   a small realm: its name is written smaller
Name   = Falskaar            instead of the world space's own name (NameRu: in Russian)
Sea    = 1                   0: no water where the world has no land
Floor  = 1                   0: flat bare land round it is left out
Up     = -14000              raised by so much; else its sea is made level with Skyrim's
Round  = 9                   its corners rounded, over so many cells
Fade   = 3                   its rim gone into the sea, over so many cells
Rough  = 1                   0: land no mod has worked on, with nothing on it, is left out
Mood   = 544275, 0.85        the light it lies in: a colour (808080: as it is), how much of it (0..1)
With   = A.esp | B.esp       only while one of these plugins is there, and then instead of what else is told of this world
