#include "Menu.h"

#include "Lang.h"
#include "Making.h"
#include "Settings.h"
#include "WorldMap.h"

// third-party header: deprecated <codecvt>, mixed enums and so on - not our warnings
#define _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
#pragma warning(push, 0)
#include <SKSEMenuFramework.h>
#pragma warning(pop)

namespace ImGui = ImGuiMCP;

namespace Menu
{
    namespace
    {
        using Lang::L;
        using Lang::S;
        using Lang::T;

        void NameTabs();  // below: the pages in the menu's language

        void Tip(S a_text)
        {
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", T(a_text));
        }

        bool Check(S a_text, bool& a_value)
        {
            const bool changed = ImGui::Checkbox(L(a_text).c_str(), &a_value);
            if (changed) Settings::Save();
            return changed;
        }

        // the value applies live while dragging, the file is written once the slider is let go
        void Slider(S a_text, float& a_value, float a_min, float a_max, const char* a_format)
        {
            ImGui::SliderFloat(L(a_text).c_str(), &a_value, a_min, a_max, a_format);
            if (ImGui::IsItemDeactivatedAfterEdit()) Settings::Save();
        }

        void World()
        {
            using Making::State;
            const auto now = Making::Now();
            const bool busy = now == State::kWorking || now == State::kChecking;
            if (now == State::kWorking) {
                const float done = Making::Done();
                ImGui::Text("%s", T(S::Building));
                ImGui::ProgressBar(done, ImGui::ImVec2{ 420.0f, 0.0f }, std::format("{}%", static_cast<int>(done * 100.0f)).c_str());
            } else {
                ImGui::Text("%s", now == State::kReady ? T(S::StateReady) : now == State::kFailed ? std::format("{}: {}", T(S::BuildFailed), Making::Why()).c_str() : now == State::kChecking ? T(S::StateWaiting) : T(S::StateNone));
            }
            ImGui::BeginDisabled(busy);
            if (ImGui::Button(L(S::Rebuild).c_str())) Making::Again();
            ImGui::EndDisabled();
            ImGui::TextWrapped("%s", T(S::RebuildTip));
            if (now != State::kReady) ImGui::TextWrapped("%s", T(S::FirstTime));
        }

        void Head(S a_text) { ImGui::Spacing(), ImGui::SeparatorText(T(a_text)); }

        void Reset(Settings::Page a_page)
        {
            ImGui::Spacing(), ImGui::Separator();
            if (!ImGui::Button(L(S::Defaults).c_str())) return;
            Settings::Defaults(a_page);
            if (a_page == Settings::Page::kWorlds) WorldMap::LandsChanged();
        }

        void __stdcall General()
        {
            auto& v = Settings::Get();
            if (Check(S::Enabled, v.enabled) && v.enabled) Making::Start();
            Tip(S::EnabledTip);
            {
                // the game's first, then by their English names, A to Z, as Detailed MiniMap has them
                static constexpr const char* kNames[]{ "Game language", "Chinese", "English", "French", "German", "Italian", "Japanese", "Polish", "Russian", "Spanish" };
                static constexpr int         kOrder[]{ Lang::kGame, Lang::kZh, Lang::kEn, Lang::kFr, Lang::kDe, Lang::kIt, Lang::kJa, Lang::kPl, Lang::kRu, Lang::kEs };
                int at = static_cast<int>(std::ranges::find(kOrder, v.language) - std::begin(kOrder)) % static_cast<int>(std::size(kOrder));
                if (ImGui::Combo(L(S::Language).c_str(), &at, kNames, static_cast<int>(std::size(kNames)))) {
                    v.language = kOrder[at];
                    Settings::Save();
                    if (const auto tasks = SKSE::GetTaskInterface()) tasks->AddTask([] { NameTabs(); });  // not while the menu draws them
                }
            }
            Head(S::SecWorld);
            World();
            Check(S::ShowBar, v.showBar);
            Check(S::KeepLoaded, v.keepLoaded), Tip(S::KeepLoadedTip);
            Head(S::SecService);
            Check(S::Debug, v.debugLog), Tip(S::DebugTip);
            Reset(Settings::Page::kGeneral);
            ImGui::SameLine();
            using Clock = std::chrono::steady_clock;
            static Clock::time_point asked{};
            const bool sure = asked != Clock::time_point{} && Clock::now() - asked < std::chrono::seconds(4);
            if (ImGui::Button(std::format("{}###resetall", T(sure ? S::ResetSure : S::ResetAll)).c_str())) {
                if (sure) Settings::DefaultsAll(), WorldMap::LandsChanged(), asked = {};
                else asked = Clock::now();
            }
        }

        void __stdcall Markers()
        {
            auto& v = Settings::Get();
            ImGui::SeparatorText(T(S::SecShown));
            Check(S::Quests, v.quests);
            Check(S::Strike, v.strike), Tip(S::StrikeTip);
            Check(S::Names, v.names), Tip(S::NamesTip);
            Check(S::Legend, v.legend), Tip(S::LegendTip);
            {
                const char* looks[]{ T(S::LegendOpen), T(S::LegendShut) };
                ImGui::BeginDisabled(!v.legend);
                if (ImGui::Combo(L(S::LegendLook).c_str(), &v.legendLook, looks, 2)) Settings::Save();
                ImGui::EndDisabled();
            }
            Check(S::Heard, v.heard), Tip(S::HeardTip);
            {
                const char* ways[]{ T(S::UnknownNone), T(S::UnknownChief), T(S::UnknownLands), T(S::UnknownAll) };
                ImGui::BeginDisabled(!v.heard);
                if (ImGui::Combo(L(S::Unknown).c_str(), &v.unknown, ways, 4)) Settings::Save();
                Tip(S::UnknownTip);
                ImGui::EndDisabled();
            }
            Head(S::SecSize);
            Slider(S::IconSize, v.iconSize, 0.5f, 2.5f, "%.2f");
            Check(S::SameSize, v.sameSize), Tip(S::SameSizeTip);
            {
                float percent = v.iconOpacity * 100.0f;
                ImGui::SliderFloat(L(S::IconOpacity).c_str(), &percent, 10.0f, 100.0f, "%.0f%%");
                v.iconOpacity = percent / 100.0f;
                if (ImGui::IsItemDeactivatedAfterEdit()) Settings::Save();
            }
            Slider(S::HereSize, v.arrowSize, 0.5f, 2.5f, "%.2f");
            Reset(Settings::Page::kMarkers);
        }

        void __stdcall View()
        {
            auto& v = Settings::Get();
            ImGui::SeparatorText(T(S::SecOpening));
            Check(S::Place, v.place), Tip(S::PlaceTip);
            Check(S::Remember, v.remember);
            ImGui::BeginDisabled(v.remember);
            Slider(S::StartTilt, v.tilt, 20.0f, 90.0f, "%.0f");
            ImGui::EndDisabled();
            Head(S::SecControls);
            Slider(S::TurnSpeed, v.turnSpeed, 0.2f, 3.0f, "%.2f");
            Check(S::InvertX, v.invertX);
            Check(S::InvertY, v.invertY);
            Reset(Settings::Page::kView);
        }

        // the mods that bring lands: which of them lie on the common map
        void Mods()
        {
            const auto& mods = Making::Mods();
            Head(S::SecMods);
            if (mods.empty()) return ImGui::TextWrapped("%s", T(S::LandsNone));
            const auto told = [](const Making::Mod& a_mod, bool a_placed) {  // its lands, each name once
                std::vector<std::string> names;
                for (const auto l : a_mod.lands) if (l->placed == a_placed) if (std::string name = Making::Name(*l); !name.empty() && std::ranges::find(names, name) == names.end()) names.push_back(std::move(name));
                std::string out;
                for (const auto& name : names) out += (out.empty() ? "" : ", ") + name;
                return out;
            };
            const bool on = Settings::Get().otherLands != 0;
            ImGui::TextWrapped("%s", T(on ? S::LandsTip : S::LandsOff));
            ImGui::BeginDisabled(!on);
            for (const auto& mod : mods) {
                if (!mod.placed) continue;
                bool shown = !Settings::Apart(mod.name);
                if (ImGui::Checkbox(std::format("{}##land", mod.name).c_str(), &shown)) {
                    Settings::SetApart(mod.name, !shown);
                    Settings::Save();
                    WorldMap::LandsChanged();
                }
                if (const auto names = told(mod, true); names != mod.name) ImGui::SameLine(), ImGui::TextDisabled("%s", names.c_str());
            }
            ImGui::EndDisabled();
            ImGui::SeparatorText(T(S::LandsOwn));
            ImGui::TextWrapped("%s", T(S::LandsOwnTip));
            for (const auto& mod : mods) if (const auto names = told(mod, false); !names.empty()) ImGui::BulletText("%s", mod.name.c_str()), ImGui::SameLine(), ImGui::TextDisabled("%s", names.c_str());
        }

        void __stdcall Lands()
        {
            auto& v = Settings::Get();
            {
                const char* ways[]{ T(S::LandsGame), T(S::LandsAll), T(S::LandsOne) };
                if (ImGui::Combo(L(S::OtherLands).c_str(), &v.otherLands, ways, 3)) Settings::Save(), WorldMap::LandsChanged();
            }
            Tip(S::OtherLandsTip);
            ImGui::BeginDisabled(!v.otherLands);
            Check(S::BetweenWorlds, v.travelWorlds), Tip(S::BetweenWorldsTip);
            ImGui::EndDisabled();
            Check(S::SeaAround, v.sea), Tip(S::SeaAroundTip);
            Mods();
            Reset(Settings::Page::kWorlds);
        }

        void __stdcall Picture()
        {
            auto& v = Settings::Get();
            ImGui::SeparatorText(T(S::SecLight));
            Check(S::FollowSun, v.followSun), Tip(S::FollowSunTip);
            Slider(S::Shadows, v.shadows, 0.0f, 1.5f, "%.2f");
            Head(S::Weather);
            Check(S::Weather, v.weather), Tip(S::WeatherTip);
            ImGui::BeginDisabled(!v.weather);
            Slider(S::WeatherMuch, v.weatherMuch, 0.2f, 1.5f, "%.2f");
            Check(S::Clouds, v.clouds);
            Check(S::Mist, v.mist);
            Check(S::Rain, v.rain);
            ImGui::EndDisabled();
            Head(S::SecDrawn);
            Slider(S::Colours, v.colours, 0.0f, 1.0f, "%.2f"), Tip(S::ColoursTip);
            Check(S::Moods, v.moods), Tip(S::MoodsTip);
            Check(S::Trees, v.trees);
            Check(S::Plants, v.plants);
            Check(S::Water, v.water);
            {
                const char* const ways[]{ T(S::TintNone), T(S::TintBlue), T(S::TintSky), T(S::TintTurquoise), T(S::TintGreen), T(S::TintSteel), T(S::TintInk), T(S::TintOwn) };
                if (ImGui::Combo(L(S::WaterTint).c_str(), &v.waterTint, ways, 8)) Settings::Save();
                Tip(S::WaterTintTip);
                if (v.waterTint == 7) {
                    float own[3]{ static_cast<float>(v.waterOwn >> 16 & 255) / 255.0f, static_cast<float>(v.waterOwn >> 8 & 255) / 255.0f, static_cast<float>(v.waterOwn & 255) / 255.0f };
                    const auto part = [&](int k) { return static_cast<int>(std::clamp(own[k], 0.0f, 1.0f) * 255.0f + 0.5f); };
                    if (ImGui::ColorEdit3(L(S::TintOwn).c_str(), own)) v.waterOwn = part(0) << 16 | part(1) << 8 | part(2);
                    if (ImGui::IsItemDeactivatedAfterEdit()) Settings::Save();
                }
            }
            Check(S::RoadsShown, v.roadsShown), Tip(S::RoadsShownTip);
            ImGui::BeginDisabled(!v.roadsShown);
            Slider(S::Roads, v.roads, 1.0f, 3.0f, "%.2f");
            ImGui::EndDisabled();
            Head(S::SecQuality);
            Check(S::Smooth, v.smooth), Tip(S::SmoothTip);
            Check(S::Materials, v.materials);
            Reset(Settings::Page::kPicture);
        }

        // added once, renamed when the language changes (an older Menu Framework without renaming: taken out and added again)
        void NameTabs()
        {
            struct Tab { S text; void(__stdcall* page)(); std::string name; };
            static Tab tabs[]{ { S::TabGeneral, General, {} }, { S::TabMarkers, Markers, {} }, { S::TabLands, Lands, {} }, { S::TabLook, Picture, {} }, { S::TabView, View, {} } };
            const std::string base = "Detailed WorldMap/";
            bool              renamed = true;
            for (auto& tab : tabs) {
                const std::string name = T(tab.text);
                if (tab.name.empty()) SKSEMenuFramework::AddSectionItem(name, tab.page), tab.name = name;
                else if (name != tab.name) {
                    if (SKSEMenuFramework::RenameSection(base + tab.name, name)) tab.name = name;
                    else renamed = false;
                }
            }
            if (renamed) return;
            for (const auto& tab : tabs) SKSEMenuFramework::DeleteSection(base + tab.name);
            for (auto& tab : tabs) tab.name = T(tab.text), SKSEMenuFramework::AddSectionItem(tab.name, tab.page);
        }
    }

    void Register()
    {
        if (!SKSEMenuFramework::IsInstalled()) {
            logger::warn("SKSE Menu Framework not found: settings only through DetailedWorldMap.ini");
            return;
        }
        SKSEMenuFramework::SetSection("Detailed WorldMap");
        NameTabs();
    }
}
