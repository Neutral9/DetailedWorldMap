#pragma once

#include "Builder.h"

#include <functional>

// Lands of other mods: files in SKSE/Plugins/DetailedWorldMap/Lands, each telling of one or several (see _ReadMe.txt there).
namespace Lands
{
    struct Land
    {
        Builder::Piece piece;
        std::string    mod;            // whose it is: the file's name
        std::string    name, ru;       // instead of the world's own; ru: in Russian
        bool           minor = false;  // a small realm: its name is written smaller
        std::string    with;           // only while one of these plugins is there (| between them), and then instead of what else is told of this world
        bool           alone = false;  // a realm of its own: a map by itself, while one is in it
    };

    std::vector<Land> Read(const std::filesystem::path& a_folder, const std::function<void(const std::string&)>& a_tell);
}
