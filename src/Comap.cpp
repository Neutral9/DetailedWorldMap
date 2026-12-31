#include "Comap.h"

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <utility>

namespace Comap
{
    namespace
    {
        // as much of JSON as is needed, with the comments and the commas too many that people leave in these files
        struct Value
        {
            char                                       kind = 0;  // { [ " 0 (0: a number, true, false: its text)
            std::string                                text;
            std::vector<std::pair<std::string, Value>> in;

            const Value* operator[](std::string_view a_key) const
            {
                for (const auto& [key, value] : in) if (key == a_key) return &value;
                return nullptr;
            }
        };

        struct Reader
        {
            std::string_view t;
            std::size_t      at = 0;

            void Skip()
            {
                while (at < t.size()) {
                    if (static_cast<unsigned char>(t[at]) <= ' ' || t[at] == ',') ++at;
                    else if (t.substr(at, 2) == "//") at = std::min(t.find('\n', at), t.size());
                    else if (t.substr(at, 2) == "/*") at = std::min(t.find("*/", at), t.size() - 2) + 2;
                    else break;
                }
            }
            bool Text(std::string& a_to)
            {
                for (++at; at < t.size(); ++at) {
                    if (t[at] == '"') return ++at, true;
                    if (t[at] == '\\' && at + 1 < t.size()) ++at;  // (\\ and \" are all there is in a path or a name)
                    a_to += t[at];
                }
                return false;
            }
            bool Read(Value& a_to, int a_deep = 0)
            {
                Skip();
                if (at >= t.size() || a_deep > 16) return false;
                const char c = t[at];
                if (c == '"') return a_to.kind = c, Text(a_to.text);
                if (c != '{' && c != '[') {
                    const auto from = at;
                    while (at < t.size() && (std::isalnum(static_cast<unsigned char>(t[at])) || t[at] == '.' || t[at] == '-' || t[at] == '+')) ++at;
                    a_to.text = t.substr(from, at - from);
                    return at > from;
                }
                a_to.kind = c;
                for (++at;;) {
                    Skip();
                    if (at >= t.size()) return false;
                    if (t[at] == (c == '{' ? '}' : ']')) return ++at, true;
                    std::string key;
                    if (c == '{') {
                        if (t[at] != '"' || !Text(key)) return false;
                        Skip();
                        if (at >= t.size() || t[at++] != ':') return false;
                    }
                    a_to.in.emplace_back(std::move(key), Value{});
                    if (!Read(a_to.in.back().second, a_deep + 1)) return false;
                }
            }
        };

        std::string Of(const Value* a_value) { return a_value ? a_value->text : std::string(); }
    }

    bool Read(std::string_view a_json, Book& a_book)
    {
        if (a_json.starts_with("\xEF\xBB\xBF")) a_json.remove_prefix(3);
        Reader reader{ a_json };
        Value  all;
        if (!reader.Read(all) || all.kind != '{') return false;
        if (const auto icons = all["iconDefinitions"]) for (const auto& [_, icon] : icons->in) {
            const auto name = Of(icon["name"]);
            const auto from = icon["source"];
            const auto called = from ? (*from)["exportNames"] : nullptr;
            if (name.empty() || !called || called->in.empty()) continue;  // (what is said of the game's own is how they sound)
            Drawing d{ Of((*from)["path"]), called->in.front().second.text, called->in.back().second.text, 1.0f };
            if (const auto scale = icon["scale"]) d.scale = std::strtof(scale->text.c_str(), nullptr);
            if (!(d.scale > 0.05f && d.scale < 20.0f)) d.scale = 1.0f;
            a_book.icons[name] = std::move(d);
        }
        if (const auto marks = all["mapMarkers"]) for (const auto& [_, mark] : marks->in) {
            const auto ref = Of(mark["refID"]);
            const auto bar = ref.find('|');
            if (bar == std::string::npos) continue;
            Told told{ ref.substr(0, bar), static_cast<std::uint32_t>(std::strtoul(ref.c_str() + bar + 1, nullptr, 16)) & 0xFFFFFF, Of(mark["iconName"]), std::atoi(Of(mark["icon"]).c_str()) };
            if (told.form && (!told.icon.empty() || (told.type > 0 && told.type < 60))) a_book.marks.push_back(std::move(told));
        }
        return true;
    }

    std::vector<Icon> Number(const Book& a_book, int a_first, int a_most, const std::function<std::uint32_t(const Told&)>& a_find, std::map<std::uint32_t, int>& a_types)
    {
        std::vector<Icon>          out;
        std::map<std::string, int> known;
        for (const auto& told : a_book.marks) {
            const auto form = a_find(told);
            if (!form) continue;
            if (told.icon.empty()) { a_types[form] = told.type; continue; }
            const auto of = a_book.icons.find(told.icon);
            if (of == a_book.icons.end()) continue;
            auto [at, fresh] = known.try_emplace(told.icon, a_first + static_cast<int>(out.size()));
            if (fresh) {
                if (at->second >= a_most) { known.erase(at); continue; }
                out.push_back({ at->second, told.icon, of->second });
            }
            a_types[form] = at->second;
        }
        return out;
    }

    int Kind(std::string_view a_icon)
    {
        // the first that is found in the name; the numbers: Kinds::kAll
        static constexpr std::pair<std::string_view, int> kWords[]{
            // (Beyond Skyrim's go by numbers)
            { "BS099", 0 }, { "BS102", 0 }, { "BS224", 7 }, { "BS219", 85 }, { "BS220", 83 }, { "BS108", 13 }, { "BS122", 16 }, { "BS126", 15 },
            { "BS111", 39 }, { "BS228", 55 }, { "BS230", 55 }, { "BrumaCity", 0 }, { "Frostcrag", 76 }, { "Whispers", 39 }, { "TravelIcon", 55 }, { "SkyrimMarker", 55 },
            { "CyrodiilMarker", 55 }, { "ShiveringGate", 109 }, { "ShiveringPortal", 109 }, { "SIPortal", 109 }, { "ShiveringRuins", 108 }, { "SIRuins", 108 }, { "RuinedShivering", 108 }, { "ShiveringSettlement", 107 },
            { "ShiveringTown", 107 }, { "Shivering", 54 }, { "DwemerLift", 36 }, { "Dwemer", 16 }, { "Shipwreck", 19 }, { "SoulCairnRuins", 35 }, { "SoulCairnTower", 96 }, { "SoulCairn", 97 },
            { "RuinedTavern", 95 }, { "Ruined", 34 }, { "RedguardRuin", 87 }, { "Redguard", 33 }, { "SnowElf", 32 }, { "ElvenRuin", 85 }, { "ForgottenVale", 86 }, { "Daedric", 41 },
            { "Pentagram", 41 }, { "Oblivion", 98 }, { "Deadlands", 98 }, { "FortDawnguard", 70 }, { "CastleVolkihar", 71 }, { "Companions", 65 }, { "Thieves", 66 }, { "DarkBrotherhood", 67 },
            { "Nightingale", 68 }, { "Vigilants", 69 }, { "BardsCollege", 72 }, { "HighHrothgar", 73 }, { "ImperialOutpost", 74 }, { "PenitusOculatus", 74 }, { "LOTD", 75 }, { "Thalmor", 51 },
            { "AncientImperial", 84 }, { "Alessian", 84 }, { "Akaviri", 83 }, { "BreticFort", 7 }, { "Bretic", 88 }, { "Cyrodil", 89 }, { "Dunmeri", 90 }, { "Argonian", 91 },
            { "Bosmeri", 92 }, { "Khajiit", 93 }, { "OldNord", 94 }, { "MasleaCity", 0 }, { "Castle", 121 }, { "Palace", 121 }, { "MageTower", 76 }, { "Mage", 39 },
            { "Coven", 40 }, { "CronvangrClan", 78 }, { "QuarraClan", 78 }, { "Crypt", 77 }, { "Graveyard", 30 }, { "Barrow", 30 }, { "Xanmeer", 105 }, { "Town", 1 },
            { "Settlement", 2 }, { "Manor", 2 }, { "Clearing", 100 }, { "Grove", 20 }, { "Oasis", 99 }, { "Island", 42 }, { "Volcano", 103 }, { "Peak", 44 },
            { "ThroatOfTheWorld", 44 }, { "Caravan", 47 }, { "Campfire", 101 }, { "MinotaurCamp", 104 }, { "Riekling", 49 }, { "Karstaag", 79 }, { "ReachTribe", 31 }, { "Mineshaft", 82 },
            { "Jewel", 26 }, { "AnimalDen", 27 }, { "FalmerHive", 28 }, { "GlacialCave", 29 }, { "LargeCavern", 80 }, { "RootDungeon", 81 }, { "Battle", 43 }, { "Jail", 45 },
            { "Fishing", 46 }, { "Pogfish", 46 }, { "Checkpoint", 48 }, { "BorderCrossing", 106 }, { "Pirates", 52 }, { "Corsairs", 102 }, { "Book", 53 }, { "Tavern", 37 },
            { "Store", 38 }, { "Smith", 56 }, { "Alchemist", 57 }, { "Fletcher", 58 }, { "Tailor", 59 }, { "Warehouse", 60 }, { "EastEmpire", 61 }, { "Fence", 62 },
            { "Bank", 63 }, { "Oven", 64 },
        };
        for (const auto& [word, kind] : kWords) if (a_icon.find(word) != std::string_view::npos) return kind;
        return -1;
    }
}
