#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Other mods' own marker icons, as Map Marker Framework (CoMAP) is told of them: Data/MapMarkers/<plugin>.json says which
// marker gets which icon, and in what .swf the icon is drawn. Atlas Map Markers and Beyond Skyrim come with such files too.
namespace Comap
{
    struct Drawing
    {
        std::string path;            // under MapMarkers; none: the framework's own
        std::string known, unknown;  // what they are called in it
        float       scale = 1.0f;
    };
    struct Told
    {
        std::string   plugin;
        std::uint32_t form = 0;
        std::string   icon;      // by its name, or
        int           type = 0;  // ...one of the game's
    };
    struct Book
    {
        std::map<std::string, Drawing> icons;
        std::vector<Told>              marks;
    };
    bool Read(std::string_view a_json, Book& a_book);  // over what is in it. False: not to be understood

    struct Icon
    {
        int         type;  // Markers' number for it
        std::string name;
        Drawing     from;
    };
    // the ones that are used, numbered from a_first on; a_find: a marker's form, 0 if it is not there
    std::vector<Icon> Number(const Book& a_book, int a_first, int a_most, const std::function<std::uint32_t(const Told&)>& a_find, std::map<std::uint32_t, int>& a_types);

    int Kind(std::string_view a_icon);  // of Kinds::kAll, by its name; -1: there is no telling
}
