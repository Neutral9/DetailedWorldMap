#pragma once

#include "GameFiles.h"

#include <array>

// The game's own map icons, as its map menu has them: vector drawings in Interface\map.swf (a UI mod's in its place too),
// drawn once into one picture.
namespace Markers
{
    inline constexpr int kGame = 60;     // RE::MARKER_TYPE
    inline constexpr int kTypes = 1024;  // ...and from 60 on those of other mods (Comap)
    inline constexpr int kCell = 96;   // an icon's square in the picture, px

    struct Icon
    {
        float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
        float size = 0.0f;  // how big next to the others (1: as most are). 0: none
    };

    struct Sheet
    {
        int                                     width = 0, height = 0;
        std::vector<std::uint32_t>              pixels;  // RGBA, straight alpha
        std::array<std::array<Icon, 2>, kTypes> icons;   // a type's: known by hearsay, discovered
    };

    // false: no icon in it
    struct Extra  // another mod's
    {
        int                     type;
        const GameFiles::Bytes* swf;
        std::string             known, unknown;  // their names in it
        float                   scale;
    };
    void Skyui(const GameFiles::Bytes& a_swf, std::vector<Extra>& a_extra);  // the game's own again, as SkyUI's map keeps them apart (skyui\\mapmarkerart.swf: icon sets put theirs there)
    // false: no icon in the first. The extra ones go over it
    bool Draw(const GameFiles::Bytes& a_swf, const std::vector<Extra>& a_extra, Sheet& a_out);
}
