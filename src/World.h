#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

// A world space as Builder wrote it (world.dmw, world.dmt): its land, and every model of it once, with where each stands.
namespace World
{
    inline constexpr float kCell = 4096.0f;
    inline constexpr int   kSide = 32;       // the land's points a cell, as the game's own
    inline constexpr float kStep = 128.0f;
    inline constexpr int   kHues = 16;
    inline constexpr int   kLevels = 4;      // ...every 128 units, 256, 512, 1024
    inline constexpr int   kLods = 6;        // a model whole, and five simpler ones: this many points across its radius
    inline constexpr float kFine[kLods - 1]{ 40.0f, 20.0f, 10.0f, 5.0f, 2.2f };
    inline constexpr std::uint32_t kWater = 2;  // a model's kind: 0 an object, 1 land, 2 water, 3 a crown, 4 a bush, 5 grass

    struct Model
    {
        std::uint32_t kind;
        std::int32_t  base;                        // its first vertex
        std::uint32_t first[kLods], count[kLods];  // its corners, by the level
    };

    struct Level
    {
        std::vector<std::uint16_t> heights;  // (wide * side + 1) * (high * side + 1), rows from the south
        std::vector<std::uint8_t>  codes;
    };

    struct Data
    {
        int                       x = 0, y = 0, wide = 0, high = 0;  // its cells: the south-west one, how many
        float                     low = 0.0f, unit = 0.0f;           // a height: low + unit * n
        Level                     levels[kLevels];
        std::vector<std::uint8_t> present;  // wide * high: the cell is on it
        std::vector<std::uint8_t> snow;     // how much of the land is snow, a point every 128 units
        std::vector<std::uint8_t> hues;     // the land's colours, kHues x kHues a cell, packed as BC1

        std::vector<Model>                 models;  // by their kind
        std::vector<float>                 verts;
        std::vector<std::uint32_t>         indices;
        std::vector<float>                 roads;  // triangles
        std::vector<std::uint32_t>         which;   // what stands there, cell by cell, in each the biggest first: its model
        std::vector<std::array<float, 13>> places;  // three rows; the tint, below nought: its material or its leaves' look (0 .. 15) + 16 * its texture's colour (5 6 5 bits, 0: not known)
        std::vector<std::array<float, 4>>  bounds;  // a sphere round it
        std::vector<std::uint32_t>         starts;  // by cell (wide * high + 1): its first
    };

    bool Read(const std::filesystem::path& a_folder, Data& a_out);
}
