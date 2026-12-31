#pragma once

#include "Builder.h"

// The worlds as they are made (Builder) and brought in (Render): once at the game's start where the plugins or archives are
// not those they were made of, or when asked for.
namespace Making
{
    enum class State { kNone, kChecking, kWorking, kReady, kFailed };

    void        Start();               // main thread, the game's data loaded: made if need be
    void        Again();               // made anew
    State       Now();
    float       Done();                // 0 .. 1, while it is made
    std::string Why();                 // it failed
    bool        Has();                 // the map is there to be shown
    bool        There();               // ...and on the GPU
    void        Bring();               // onto the GPU, on a thread, if it is not
    struct Lying;
    void Ahead(const Lying* a_one);  // it is asked for next: read already, beside the one shown (Only and Bring take it then); null: it is not wanted any more

    // main thread: the worlds that lie on the map, side by side (Builder::kParts, and those of other mods: Lands)
    struct Lying
    {
        const Builder::Piece* piece;
        RE::TESWorldSpace*    world;
        std::string           name, ru;  // told by its file; else the world's own
        bool                  alone;     // a realm of its own: on no map but its own
        bool                  placed;    // it has a place on the common map, taken or not
        bool                  minor;     // a small realm: its name is written smaller
    };
    const std::vector<Lying>& Worlds();
    struct Mod  // one that brings lands
    {
        std::string               name;
        std::vector<const Lying*> lands;
        bool                      placed;  // any of them has a place on the common map
    };
    const std::vector<Mod>&   Mods();
    void                      Apart();  // main thread: those the settings leave off the common map (Settings::Apart) are taken off it, or put back
    const char*               Name(const Lying& a_one);
    void                      Only(const Lying* a_one);     // that one alone is shown (nullptr: all of them): brought in anew if it is another
    const Lying*              OnlyOne();
    bool                      Shows(const Lying& a_one);
    const Lying*              On(RE::TESWorldSpace* a_world);  // the one a space is, or lies in by the same numbers (a walled city's)
    const Lying*              Above(RE::TESWorldSpace* a_world);  // ...or belongs to in any way; nullptr: a world of its own
    // a place in a world space -> on the map. False: it is not on it
    // (a_any: also on one that is not shown now, but could be chosen: Listed)
    bool                      ToMap(RE::TESWorldSpace* a_world, RE::NiPoint3& a_at, bool a_any = false);
    bool                      Listed(const Lying& a_one);          // shown, or among those that lie side by side
    const Lying*              Under(const RE::NiPoint3& a_at);     // of the listed ones, whose place on the map it is
    const Lying*              FromMap(RE::NiPoint3& a_at);  // ...and back; nullptr: between the worlds
}
