# Detailed WorldMap

An SKSE plugin for Skyrim Special Edition / Anniversary Edition: the world map as a detailed 3D model, built from your own game's files.

- The whole of Skyrim and Solstheim with everything that stands there: mountains, towns house by house, bridges, trees, bushes, rivers and sea, as your plugins, meshes and landscape mods have it. No ready-made pictures or LOD: what you play is what is on the map.
- Turn, tilt and zoom freely, from the whole province down to a single street. Mouse, keyboard and gamepad.
- Lit by the game's sun as it stands when the map is opened, with real shadows, by moonlight at night (can be switched off).
- The textures' own colours, a mood of their own for some worlds (the Soul Cairn violet and black), a choice of the water's colour.
- The weather over the map: clouds, mist, rain and snow, as the game has it round you. Each part can be switched off.
- Cleared places are crossed out; any place can be crossed out by hand, or the line taken off it (X, the middle mouse button, the left stick pressed).
- Worlds: as in the game (only the one you are in), all on one map side by side, or one at a time, chosen from a list (Q).
- The lands of 25 mods are known to the map (`Lands/*.ini`), others can be added by a small text file. Each mod can be taken off the common map in the settings.
- Search (F): any place by a part of its name, in all the worlds.
- A strip of markers at the foot of the map: a click shows or hides a kind, a right click leaves only it.
- Icons of the game's own map and of mods that replace them; the marker types of CoMAP (Map Marker Framework) are read by themselves and get their own names and buttons.
- Your own marks: coloured pins and signs (enemy, loot, trader, home, locked...) or any marker icon, as many as you like, kept in the save. The game's own destination marker is there too.
- Fast travel by a click, to the discovered places of the other worlds as well (can be switched off).
- Quest targets, the ones in other worlds too; opened from the journal the map shows the quest.
- It opens where you closed it: the same place, zoom, turn and world.
- Settings menu in nine languages (English, Russian, French, Italian, German, Spanish, Polish, Chinese (traditional), Japanese); the texts are plain files in `SKSE/Plugins/DetailedWorldMap/Translations`.

## Requirements

- SKSE64
- Address Library for SKSE Plugins
- Optional: [SKSE Menu Framework](https://www.nexusmods.com/skyrimspecialedition/search/?gsearch=SKSE%20Menu%20Framework), for the in-game settings menu only. Without it the map works the same, set through the ini

## The first start

The map is built once, in the background, from the main menu on; a bar shows how far it is. It takes some tens of seconds up to a minute and a half, depending on the mods. Until it is ready the map key opens the game's own map. Later starts use what was built; it is made anew by itself when the plugins or archives change. After changing loose meshes press "Rebuild the map" in the settings.

What is built is kept in `SKSE/Plugins/DetailedWorldMap/World` (in Mod Organizer 2: in the overwrite folder). About 130 MB for Skyrim and Solstheim, more with the lands of mods. It can be deleted at any time.

## How it works

- **Building.** `Builder` reads the plugins (every record as the last plugin has it), the landscape and the models from the archives and loose files, on a few threads. Each model is simplified into six levels, trees and bushes become simple shapes taken from their own leaves; the roads come from the navmesh. `World` packs and reads the result.
- **Rendering.** A renderer of its own (D3D11) draws a tilted orthographic picture: every model once on the GPU, whatever number of it stands there, each as fine as its size on the screen asks for. A picture is drawn only when something has moved; panning reuses the last one. First what is where, then each point of the screen gets its colour once; the shadows are kept while the map is open.
- **Video memory.** Points are packed into 8 bytes, corners into 2, models that several lands have in common are kept once: about 300 MB with the picture itself for Skyrim and Solstheim, some 800 MB with 49 lands at once. It can be given back whenever the map is closed (`KeepLoaded = 0`).
- **Display.** The map is a menu in the place of the game's own; the world behind it stands still and is not drawn meanwhile.

## Settings

`SKSE/Plugins/DetailedWorldMap.ini` holds the defaults and explains each; the in-game menu (SKSE Menu Framework → Detailed WorldMap) saves into `DetailedWorldMap_User.ini`, which overrides it key by key.

For reports: turn on the detailed log (menu → General → Service, or `DebugLog = 1`). A panel on the map then shows the time and the video memory it takes, and `DetailedWorldMap.log` gets the same.

### Lands of mods

`SKSE/Plugins/DetailedWorldMap/Lands` has a file for each mod with a world of its own; `_ReadMe.txt` there explains how to write one. Lands of mods that are not installed are left out.

Beyond Reach, Beyond Skyrim - Bruma, DAc0da, DarkenD, Falskaar, GLENMORIL, King of the Murkmire, Lordbound, Midnight Sun, Midwood Isle, Morrowind, Northpoint, Olenveld, Rigmor of Cyrodiil, Saints and Seducers Extended Cut, Siege at Icemoth, Sleepwalking Into A Nightmare, Summerset Isle, The Frozen Heart, The Gray Cowl of Nocturnal, Unslaad, VIGILANT, Vominheim, Warden of the Coast, Wyrmstooth; and the game's own Apocrypha.

## Known limits

- What Base Object Swapper swaps is shown as the plugins have it, not as swapped.
- Things enabled or disabled by quests while you play are shown as the plugins have them.

## Building from source

Requirements: Visual Studio 2022 (C++ desktop development), [xmake](https://xmake.io).

```
git clone --recursive https://github.com/Neutral9/DetailedWorldMap.git
cd DetailedWorldMap
xmake f -p windows -m releasedbg
xmake build
```

Build from PowerShell or a VS developer prompt (from Git Bash xmake may pick MinGW). `xmake install` copies the plugin, the ini, the translations and the lands into `%XSE_TES5_MODS_PATH%/DetailedWorldMap` (a Mod Organizer 2 mod folder).

Layout:

- `src/` – the plugin: `Builder`, `Shapes`, `Foliage`, `GameFiles` (the world made from the game's files), `Making` (when it is made, which worlds there are), `Lands` (those of mods), `World` (its files), `Tones` (the textures' colours), `Render`, `Shader`, `Sky` (the picture, the weather), `WorldMap` (the menu, markers, input), `Markers`, `Kinds`, `Comap` (icons and their kinds), `Notes` (your own marks), `Menu`, `Settings`, `Lang`, and what draws it all on the screen: `Overlay`, `Fonts`
- `dist/` – files shipped with the plugin: the default ini, translations, lands of mods
- `extern/SKSEMenuFramework.h` – the SKSE Menu Framework API header
- `lib/commonlibsse-ng` – CommonLibSSE-NG (submodule)

## License

GPL-3.0, see [LICENSE](LICENSE). You may use, change and share it, also in mod packs and translations, as long as what you share stays under the same license with its source open and the author named.

No files of the game or of other mods are included: the map is made on your computer from what you have installed.

Third-party code:

- [CommonLibSSE-NG / CommonLibVR](https://github.com/alandtse/CommonLibVR) – GPL-3.0, included as a submodule.
- `extern/SKSEMenuFramework.h` – the API header of SKSE Menu Framework, included unmodified for building; it belongs to its author and is covered by that project's terms.
- [Local Map Upgrade](https://github.com/alexsylex/LocalMapUpgrade) by alexsylex – MIT: where the game's functions for the destination marker are.
