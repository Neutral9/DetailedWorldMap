#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// The world made out of the game's own files, on threads of its own: every plugin read as the game loads it (the last one
// wins), every model of the open world and of its walled cities once with simpler ones of it, where each stands, the land, the
// roads. Written as world.dmt and world.dmw (World.h reads them), a folder a world space. Nothing of the running game is touched.
namespace Builder
{
    struct Source
    {
        std::vector<std::filesystem::path> plugins;   // in load order
        std::vector<std::filesystem::path> archives;  // the later over the earlier
        std::filesystem::path              data;      // its loose files over all archives
    };

    // a world space's place on the map: all of them lie on one, side by side
    struct Piece
    {
        std::string   plugin;     // "Skyrim.esm"
        std::uint32_t form;       // the world space's form there
        int           x0, y0, x1, y1;  // its own cells that are taken
        int           dx, dy;     // moved by so many cells
        float         dz;         // ...and up by this; NaN: so that its sea is level with Skyrim's
        int           over;       // what stands so many cells past them is taken as well
        bool          sea;        // water where there is no land too
        bool          floor;      // flat bare land is part of it (else: only what lies past its rim)
        int           from;       // no land is taken south of this row: another country's shore
        int           group;      // those of one lie on one sheet, its rim goes round them all
        float         round, fade;  // the sheet's corners rounded, its rim gone into nothing over so many cells
        float         mood[4]{};    // the light it lies in: a colour (0.5: as it is), how much of it (0 .. 1). Not built in: only drawn
        bool          rough = true; // land as the world's own plugin has it, no mod at work there and nothing on it, is part of it
    };

    // Skyrim in the middle; Solstheim over the sea in the north-east, at the same level of it; the Forgotten Vale in the west
    inline const Piece kParts[]{
        { "Skyrim.esm", 0x3C, -57, -43, 61, 50, 0, 0, 0.0f, 2, true, true, -1000, 0, 17.0f, 5.0f },
        { "Dragonborn.esm", 0x800, -5, -7, 30, 31, 67, 19, -14256.0f, 0, true, true, 2, 0, 17.0f, 5.0f },
        { "Dawnguard.esm", 0xBB5, -16, -13, 11, 14, -73, 21, 0.0f, 1, false, false, -1000, 2, 8.0f, 2.2f },         // the Forgotten Vale
        { "Dawnguard.esm", 0x1408, -10, -9, 11, 7, -76, -22, 0.0f, 0, false, true, -1000, 3, 5.0f, 2.2f, { 0.33f, 0.26f, 0.46f, 0.85f } },          // the Soul Cairn
        { "Dawnguard.esm", 0x1DB8, -6, -8, 4, 4, 80, -22, 0.0f, 1, false, false, -1000, 4, 2.5f, 1.2f },            // Dayspring Canyon: Fort Dawnguard
    };

    struct Target
    {
        std::vector<Piece>    parts;
        std::filesystem::path folder;
    };

    struct Progress
    {
        std::atomic<float> done = 0.0f;  // 0 .. 1
        std::atomic_bool   stop = false;
    };

    struct Result
    {
        bool        ok = false;
        std::string why;
        std::size_t models = 0, things = 0, missing = 0, bytes = 0;
        double      seconds = 0.0;
    };

    // changes when the plugins or archives do
    std::uint64_t Signature(const Source& a_source, const std::vector<Target>& a_targets);

    Result Build(const Source& a_source, const std::vector<Target>& a_targets, Progress& a_progress);
}
