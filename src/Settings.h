#pragma once

// DetailedWorldMap.ini, the user's own changes in DetailedWorldMap_User.ini
namespace Settings
{
    struct Values
    {
        bool  enabled = true;      // on the map key instead of the game's own map
        bool  keepLoaded = true;   // the world stays on the GPU while the map is closed
        bool  showBar = true;      // the progress on the screen while the world is built
        int   language = 0;        // Lang::Id: 0 as the game, 1 English, 2 Russian...
        bool  debugLog = false;

        float iconSize = 1.0f, iconOpacity = 1.0f, arrowSize = 1.0f;
        bool  sameSize = true;     // the icons, however far one is zoomed
        int   otherLands = 2;      // 0 only the one the character is in, as the game has it; 1 all of them on one map; 2 one at a time, whichever is chosen
        bool  travelWorlds = true; // fast travel from one world to another
        bool  strike = true;       // a line through the places that are cleared
        bool  names = false, heard = true, quests = true;
        int   unknown = 1;         // places the game does not tell of yet: 0 none, 1 the other lands' chief ones, 2 all of theirs, 3 Skyrim's too
        bool  legend = true;       // the strip of the markers' kinds
        int   legendLook = 0;      // its icons: 0 as those of discovered places, 1 of undiscovered ones
        std::array<std::uint64_t, 4> hidden{};  // the kinds switched off there, a bit each (Kinds.h)
        bool  Off(int a_kind) const { return hidden[static_cast<std::size_t>(a_kind / 64)] >> (a_kind % 64) & 1; }
        void  SetOff(int a_kind, bool a_off) { auto& of = hidden[static_cast<std::size_t>(a_kind / 64)]; of = (of & ~(1ull << (a_kind % 64))) | (static_cast<std::uint64_t>(a_off) << (a_kind % 64)); }
        bool  remember = true;     // zoom and tilt
        bool  place = true;        // it opens where it was closed
        float tilt = 60.0f;        // degrees over the ground, 90: straight from above
        float range = 40000.0f;    // world units from the screen's middle to its top
        float turnSpeed = 1.0f;
        bool  invertX = false, invertY = false;
        bool  miscShown = true;    // the journal's Miscellaneous entry is active (read off the journal)

        bool  sea = true;          // poured round the lands
        bool  smooth = true, followSun = true, trees = true, plants = true, water = true, materials = true, roadsShown = false;
        float shadows = 1.5f, roads = 1.0f;
        float colours = 1.0f;      // how much of the textures' own there is, 0: one sepia
        bool  moods = true;        // some worlds in a light of their own
        bool  weather = true, clouds = true, mist = true, rain = true;  // over the picture; rain: snow too
        float weatherMuch = 1.5f;  // how clearly
        int   waterTint = 0, waterOwn = 0x2A5A78;  // 0 as it is drawn, 1 .. 6 a colour (Tint), 7 the player's own (RRGGBB)
    };

    Values& Get();
    void    Load();
    void    Save();
    // the mods whose lands are left off the common map (by Lands' names): each a map of its own, while one is there
    bool    Apart(const std::string& a_mod);
    void    SetApart(const std::string& a_mod, bool a_on);  // (Save is for the caller)
    enum class Page { kGeneral, kMarkers, kView, kWorlds, kPicture };  // as the menu has them
    void    Defaults(Page a_page);
    void    DefaultsAll();  // but the language
}
