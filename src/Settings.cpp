#include "Settings.h"

#include <fstream>
#include <sstream>

namespace Settings
{
    namespace
    {
        Values                values;
        std::mutex            apartLock;
        std::set<std::string> apart;  // under apartLock
        using Ini = std::unordered_map<std::string, std::string>;

        template <class V, class F>
        void Each(V& v, F&& f)
        {
            f("Enabled", v.enabled), f("KeepLoaded", v.keepLoaded), f("ShowProgress", v.showBar), f("Language", v.language), f("DebugLog", v.debugLog);
            f("IconSize", v.iconSize), f("IconOpacity", v.iconOpacity), f("IconSameSize", v.sameSize), f("OtherLands", v.otherLands), f("TravelBetweenWorlds", v.travelWorlds), f("ArrowSize", v.arrowSize), f("TownNames", v.names), f("Undiscovered", v.heard), f("UnknownPlaces", v.unknown), f("Quests", v.quests), f("CrossOutCleared", v.strike), f("Legend", v.legend), f("LegendIcons", v.legendLook), f("HiddenKinds", v.hidden[0]), f("HiddenKinds2", v.hidden[1]), f("HiddenKinds3", v.hidden[2]), f("HiddenKinds4", v.hidden[3]);
            f("RememberView", v.remember), f("RememberPlace", v.place), f("Tilt", v.tilt), f("Range", v.range), f("TurnSpeed", v.turnSpeed), f("InvertX", v.invertX), f("InvertY", v.invertY), f("MiscShown", v.miscShown);
            f("Smooth", v.smooth), f("FollowSun", v.followSun), f("Shadows", v.shadows), f("Roads", v.roads), f("RoadsShown", v.roadsShown), f("Trees", v.trees), f("Bushes", v.plants), f("Water", v.water), f("SeaAround", v.sea), f("Materials", v.materials), f("Colours", v.colours), f("Moods", v.moods), f("Weather", v.weather), f("WeatherVisible", v.weatherMuch), f("Clouds", v.clouds), f("Mist", v.mist), f("RainAndSnow", v.rain), f("WaterTint", v.waterTint), f("WaterOwnColour", v.waterOwn);
        }

        std::filesystem::path PathOf(const char* a_name) { return std::filesystem::path("Data/SKSE/Plugins") / a_name; }

        void Read(const char* a_name, Values& a_out)
        {
            std::ifstream file(PathOf(a_name));
            Ini           ini;
            for (std::string line; std::getline(file, line);) {
                const auto eq = line.find('=');
                if (line.empty() || line[0] == ';' || line[0] == '[' || eq == std::string::npos) continue;
                const auto trim = [](std::string s) {
                    const auto a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
                    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
                };
                ini[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
            }
            if (const auto it = ini.find("OwnMaps"); it != ini.end()) {
                std::scoped_lock guard(apartLock);
                apart.clear();
                std::istringstream list(it->second);
                for (std::string name; std::getline(list, name, '|');) if (!name.empty()) apart.insert(name);
            }
            Each(a_out, [&](const char* a_key, auto& a_value) {
                const auto it = ini.find(a_key);
                if (it == ini.end()) return;
                using T = std::remove_reference_t<decltype(a_value)>;
                if constexpr (std::is_same_v<T, bool>) {
                    a_value = it->second == "1" || it->second == "true";
                } else {
                    T          v{};
                    const auto r = std::from_chars(it->second.data(), it->second.data() + it->second.size(), v);
                    if (r.ec == std::errc()) a_value = v;
                }
            });
            const auto within = [](float& v, float a, float b, float d) { v = std::isfinite(v) ? std::clamp(v, a, b) : d; };
            within(a_out.iconSize, 0.5f, 2.5f, 1.0f), within(a_out.iconOpacity, 0.1f, 1.0f, 1.0f), within(a_out.arrowSize, 0.5f, 2.5f, 1.0f), within(a_out.tilt, 20.0f, 90.0f, 60.0f), within(a_out.range, 1000.0f, 400000.0f, 40000.0f);
            a_out.unknown = std::clamp(a_out.unknown, 0, 3), a_out.otherLands = std::clamp(a_out.otherLands, 0, 2), a_out.legendLook = std::clamp(a_out.legendLook, 0, 1), a_out.waterTint = std::clamp(a_out.waterTint, 0, 7), a_out.waterOwn = std::clamp(a_out.waterOwn, 0, 0xFFFFFF);
            within(a_out.turnSpeed, 0.2f, 3.0f, 1.0f), within(a_out.shadows, 0.0f, 1.5f, 1.5f), within(a_out.roads, 0.0f, 3.0f, 1.0f), within(a_out.colours, 0.0f, 1.0f, 1.0f), within(a_out.weatherMuch, 0.2f, 1.5f, 1.5f);
        }

        void ApplyLog() { spdlog::default_logger()->set_level(values.debugLog ? spdlog::level::info : spdlog::level::warn); }
    }

    Values& Get() { return values; }

    void Load()
    {
        values = {};
        Read("DetailedWorldMap.ini", values);
        Read("DetailedWorldMap_User.ini", values);
        ApplyLog();
    }

    void Save()
    {
        ApplyLog();
        std::ostringstream out;
        out << "[Map]\n";
        Each(values, [&](const char* a_key, auto& a_value) { out << a_key << " = " << +a_value << '\n'; });
        {
            std::scoped_lock guard(apartLock);
            out << "OwnMaps = ";
            for (bool first = true; const auto& name : apart) out << (std::exchange(first, false) ? "" : "|") << name;
            out << '\n';
        }
        std::ofstream file(PathOf("DetailedWorldMap_User.ini"), std::ios::binary | std::ios::trunc);
        file << out.str();
        if (!file) logger::warn("settings: DetailedWorldMap_User.ini could not be written");
    }

    bool Apart(const std::string& a_mod)
    {
        std::scoped_lock guard(apartLock);
        return apart.contains(a_mod);
    }

    void SetApart(const std::string& a_mod, bool a_on)
    {
        std::scoped_lock guard(apartLock);
        if (a_on) apart.insert(a_mod); else apart.erase(a_mod);
    }

    namespace
    {
        Values Shipped(bool a_lands)  // the ini's own; a_lands: which mods' lands lie apart too
        {
            Values     d;
            const auto were = [] { std::scoped_lock guard(apartLock); return apart; }();
            Read("DetailedWorldMap.ini", d);
            if (!a_lands) {
                std::scoped_lock guard(apartLock);
                apart = were;
            }
            return d;
        }
    }

    void Defaults(Page a_page)
    {
        const auto d = Shipped(a_page == Page::kWorlds);
        auto&      v = values;
        switch (a_page) {
        case Page::kGeneral: v.enabled = d.enabled, v.keepLoaded = d.keepLoaded, v.showBar = d.showBar, v.debugLog = d.debugLog; break;
        case Page::kMarkers: v.iconSize = d.iconSize, v.iconOpacity = d.iconOpacity, v.sameSize = d.sameSize, v.arrowSize = d.arrowSize, v.names = d.names, v.heard = d.heard, v.unknown = d.unknown, v.quests = d.quests, v.strike = d.strike, v.legend = d.legend, v.legendLook = d.legendLook, v.hidden = d.hidden; break;
        case Page::kView: v.remember = d.remember, v.place = d.place, v.tilt = d.tilt, v.range = d.range, v.turnSpeed = d.turnSpeed, v.invertX = d.invertX, v.invertY = d.invertY; break;
        case Page::kWorlds: v.otherLands = d.otherLands, v.travelWorlds = d.travelWorlds, v.sea = d.sea; break;
        case Page::kPicture: v.smooth = d.smooth, v.followSun = d.followSun, v.shadows = d.shadows, v.roads = d.roads, v.roadsShown = d.roadsShown, v.trees = d.trees, v.plants = d.plants, v.water = d.water, v.materials = d.materials, v.colours = d.colours, v.moods = d.moods, v.weather = d.weather, v.weatherMuch = d.weatherMuch, v.clouds = d.clouds, v.mist = d.mist, v.rain = d.rain, v.waterTint = d.waterTint, v.waterOwn = d.waterOwn; break;
        }
        Save();
    }

    void DefaultsAll()
    {
        const auto old = values;
        values = Shipped(true);
        values.miscShown = old.miscShown, values.language = old.language;
        Save();
    }
}
