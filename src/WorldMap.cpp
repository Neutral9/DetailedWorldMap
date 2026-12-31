#include "WorldMap.h"

#include "Fonts.h"
#include "Comap.h"
#include "Kinds.h"
#include "Lang.h"
#include "Making.h"
#include "Markers.h"
#include "Notes.h"
#include "Overlay.h"
#include "QuestText.h"
#include "Render.h"
#include "Settings.h"
#include "SunGlide.h"

#include <d3d11.h>
#include <fstream>
#include <numbers>
#include <thread>
#include <wrl/client.h>

#define _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
#pragma warning(push, 0)
#include <SKSEMenuFramework.h>
#pragma warning(pop)
#undef PlaySound

namespace WorldMap
{
    using Clock = std::chrono::steady_clock;
    using V2 = Canvas::V2;
    using Color = Canvas::Color;
    using Lang::S;
    using Lang::T;

    namespace
    {
        constexpr std::string_view kBar = "DetailedWorldMap Progress";
        constexpr std::string_view kStill = "DetailedWorldMapStill";
        constexpr std::string_view kBye = "DetailedWorldMapBye";
        constexpr std::string_view kMiniMapLocal = "DetailedMiniMap LocalMap";
        constexpr float            kDeg = std::numbers::pi_v<float> / 180.0f;

        constexpr Color Rgb(int r, int g, int b, int a = 255) { return static_cast<Color>(a) << 24 | static_cast<Color>(b) << 16 | static_cast<Color>(g) << 8 | static_cast<Color>(r); }
        constexpr Color Fade(Color c, float a) { return (c & 0xFFFFFFu) | static_cast<Color>(static_cast<float>(c >> 24) * std::clamp(a, 0.0f, 1.0f)) << 24; }
        constexpr Color kInk = Rgb(236, 230, 214), kDim = Rgb(176, 170, 156), kGold = Rgb(240, 200, 110), kPanel = Rgb(20, 19, 16, 235);

        // how much of the way to where it should be something goes in a frame, a_time (s) its pace
        float Ease(float a_dt, float a_time) { return 1.0f - std::exp(-a_dt / a_time); }
        void  Toward(float& a_value, float a_to, float a_dt, float a_time) { a_value += (a_to - a_value) * Ease(a_dt, a_time), a_value = std::abs(a_to - a_value) < 0.004f ? a_to : a_value; }
        // there in about a_time (s), its speed changing smoothly at both ends
        float Glide(float a_value, float a_to, float& a_speed, float a_time, float a_dt)
        {
            const float w = 2.0f / a_time, e = w * a_dt, k = 1.0f / (1.0f + e + 0.48f * e * e + 0.235f * e * e * e), d = a_value - a_to, t = (a_speed + w * d) * a_dt;
            a_speed = (a_speed - w * t) * k;
            return a_to + (d + t) * k;
        }

        // ---- the marks on the map
        struct Mark
        {
            std::uint32_t       id = 0;
            int                 kind = 0;                 // Kinds.h
            float               in = 0.0f, hot = 0.0f;    // how much of it is there; how much it is pointed at
            RE::ObjectRefHandle ref;
            RE::NiPoint3        at;
            const Making::Lying* world = nullptr;
            std::string         name;
            int                 type = 0;
            bool                known = false, cleared = false;  // been there: it can be travelled to
            int                 own = -1;                         // crossed out by the player: 1, the line taken off: 0, neither: -1
            float               struck = 0.0f;                    // how much of the line there is
            bool                Struck() const { return own >= 0 ? own == 1 : cleared && Settings::Get().strike; }
        };
        // a hold's capital (RE::MARKER_TYPE: each after its castle), Raven Rock
        constexpr bool Capital(int a_type) { return (a_type >= 36 && a_type <= 52 && a_type % 2 == 0) || a_type == 54; }
        struct Aim  // a quest's target, the player's own mark
        {
            RE::NiPoint3 at;
            std::string  name;
            bool         own = false;
            float        in = 0.0f;
            bool         going = false;  // taken off, or put elsewhere: it fades where it was
        };
        struct Note  // a mark of the player's own (Notes.h)
        {
            std::uint32_t id = 0;
            RE::NiPoint3  at;
            int           kind = 0;
            float         in = 0.0f, hot = 0.0f;
            bool          going = false;
        };
        // what the box of marks offers: the game's own destination (-1), the plain pins, a picture of each kind of place
        // (of the pictures those that are there: the game's own, and those the icons of other mods bring)
        const std::vector<int>& Picks()
        {
            static const auto of = [] {
                std::vector<int> all{ -1 };
                for (int i = 0; i < Notes::kColours; ++i) all.push_back(Notes::kPins + i);
                for (const int kind : Kinds::Order()) if (kind != Kinds::kQuests && ((kind < Kinds::kCount && Kinds::kAll[kind].types.size()) || Kinds::Pictures()[static_cast<std::size_t>(kind)] >= Markers::kGame)) all.push_back(kind);
                return all;
            }();
            return of;
        }
        int PickKind(int i) { return Picks()[static_cast<std::size_t>(i)]; }
        const char* PinName(int a_kind) { return T(static_cast<S>(static_cast<int>(S::PinRed) + std::clamp(a_kind - Notes::kPins, 0, Notes::kColours - 1))); }
        std::string NoteName(int a_kind)
        {
            const char* kind = a_kind >= Notes::kPins + Notes::kPlain ? PinName(a_kind) : a_kind >= Notes::kPins ? "" : Kinds::Name(a_kind);
            return *kind ? std::vformat(T(S::OwnMarkOf), std::make_format_args(kind)) : std::string(T(S::OwnMark));
        }
        struct Home  // the character
        {
            bool         there = false;  // in the world shown
            RE::NiPoint3 at;
            float        heading = 0.0f;
        };

        struct Ask  // a question on the screen, a yes and a no
        {
            enum class What { kNone, kTravel, kUnmark, kDelete, kTell } what = What::kNone;
            std::string         text;
            RE::ObjectRefHandle to;
            RE::NiPoint3        at;
            std::uint32_t       note = 0;
        };

        // what is drawn, made on the main thread
        struct Frame
        {
            bool              has = false, ready = false, pad = false;
            Render::View      now, goal;
            float             vx = 0.0f, vy = 0.0f;
            Render::Look      look;
            Render::Weather   weather;
            std::vector<Mark> marks;
            std::vector<Aim>  aims;
            Home              home;
            std::vector<Note> notes;
            int               hover = -1, hoverAim = -1, hoverNote = -1;
            Ask               ask;
            int               askLit = -1;  // the button under the cursor
            struct Called { std::string name; float x, y; int from = 0; };  // a world, under its south rim. from: 1 a small one
            std::vector<Called> worlds;
            std::string       title;
            float             rest = 1.0f;    // 1: neither zoomed nor turned: all of it on whole pixels, 0: wherever it comes to lie
            float             opened = 0.0f;  // seconds since
            std::uint64_t     visit = 0;      // each opening its own
            float             dt = 0.0f, shown = 1.0f, ui = 1.0f;  // since the last frame; how much of the map is there: it comes and goes; ...of what is on it
            int               found = -1;     // the mark looked for
            struct Kind { int kind, count; bool on; };
            std::vector<Kind> kinds;          // the strip's; its first field is all of them
            int               kindLit = -1;
            struct Row { std::string name, where; int type; bool known; };
            struct { bool open = false, lit = false; float in = 0.0f; std::string text; std::vector<Row> rows; int first = 0, total = 0, at = -1; } find;
            struct { float in = 0.0f; int lit = -1; RE::NiPoint3 at; } pick;  // the box of marks to put at a place
            struct Land { std::string name; bool here, shown, quest; };
            struct { bool can = false, lit = false; float in = 0.0f; std::vector<Land> rows; int at = -1; } lands;  // the worlds to choose from
            std::uint64_t     scene = 0;      // another one with each world chosen
            float             waited = 0.0f, there = 1.0f;  // seconds without a picture; how much of what belongs to the world shown is there
        };
        // ---- where the strip and the search lie (h / 1080 = k)
        struct Area { float x0 = 0, y0 = 0, x1 = 0, y1 = 0; bool Has(float x, float y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; } };
        constexpr int kRows = 12;
        // the strip of kinds: a row, or as many as they need. The first field is all of them
        struct Strip
        {
            Area  area;
            int   total, across, rows;
            float each;
            V2    At(int i) const { const int row = i / across, in = std::min(across, total - row * across); return { (area.x0 + area.x1) * 0.5f + each * (static_cast<float>(i % across) + 0.5f - static_cast<float>(in) * 0.5f), area.y0 + each * (static_cast<float>(row) + 0.5f) }; }
            int   Under(float x, float y) const
            {
                for (int i = 0; i < total; ++i) if (const auto p = At(i); std::abs(x - p.x) <= each * 0.5f && std::abs(y - p.y) <= each * 0.5f) return i;
                return -1;
            }
        };
        Strip StripAt(int a_kinds, float w, float h, float k)
        {
            // (many of them: smaller, and along the whole foot)
            const int   total = a_kinds + 1;
            const bool  many = total > static_cast<int>(std::min(w - 60.0f * k, 1500.0f * k) / (46.0f * k)) * 2;
            const float each = (many ? 40.0f : 46.0f) * k;
            const int   most = std::max(static_cast<int>((many ? w - 90.0f * k : std::min(w - 60.0f * k, 1500.0f * k)) / each), 1), rows = (total + most - 1) / most, across = (total + rows - 1) / rows;
            const float wide = each * static_cast<float>(across);
            return { { (w - wide) * 0.5f, h - 58.0f * k - each * static_cast<float>(rows), (w + wide) * 0.5f, h - 58.0f * k }, total, across, rows, each };
        }
        Area FindAt(float w, float k) { return { w - 416.0f * k, 26.0f * k, w - 36.0f * k, 68.0f * k }; }
        Area RowAt(int i, float w, float k) { const auto f = FindAt(w, k); const float y = f.y1 + (10.0f + 38.0f * static_cast<float>(i)) * k; return { f.x0, y, f.x1, y + 38.0f * k }; }

        // the box of marks: at the place, over or under it. Its first row the destination and the pins, below the pictures
        struct PickBox
        {
            Area  area;
            float each;
            V2    At(int i) const { const int row = i <= Notes::kColours ? 0 : 1 + (i - Notes::kColours - 1) / kAcross, col = i <= Notes::kColours ? i : (i - Notes::kColours - 1) % kAcross; return { area.x0 + each * (static_cast<float>(col) + 0.5f) + each * 0.25f, area.y0 + each * (static_cast<float>(row) + (row ? 1.6f : 1.35f)) }; }
            int   Under(float x, float y) const
            {
                for (int i = 0; i < static_cast<int>(Picks().size()); ++i) if (const auto p = At(i); std::abs(x - p.x) <= each * 0.5f && std::abs(y - p.y) <= each * 0.5f) return i;
                return -1;
            }
            static constexpr int kAcross = 18;
            static int           Rows() { return (static_cast<int>(Picks().size()) - Notes::kColours - 1 + kAcross - 1) / kAcross; }
        };
        PickBox PickAt(float a_x, float a_y, float w, float h, float k)
        {
            const float each = 44.0f * k, wide = each * (PickBox::kAcross + 0.5f), high = each * (static_cast<float>(PickBox::Rows()) + 2.3f);
            const float x = std::clamp(a_x - wide * 0.5f, 20.0f * k, std::max(w - wide - 20.0f * k, 20.0f * k)), under = a_y + 26.0f * k, over = a_y - 62.0f * k - high;
            const float y = under + high < h - 60.0f * k ? under : over > 90.0f * k ? over : std::clamp(under, 20.0f * k, std::max(h - high - 60.0f * k, 20.0f * k));
            return { { x, y, x + wide, y + high }, each };
        }
        // the list of worlds under the title: as many columns as it needs
        struct LandBox
        {
            Area area;
            int  total, down;
            float wide, high, pad;
            Area At(int i) const { const float x = area.x0 + pad + wide * static_cast<float>(i / down), y = area.y0 + pad + high * static_cast<float>(i % down); return { x, y, x + wide, y + high }; }
            int  Under(float x, float y) const
            {
                for (int i = 0; i < total; ++i) if (At(i).Has(x, y)) return i;
                return -1;
            }
        };
        LandBox LandsAt(int a_total, float w, float h, float k)
        {
            const float high = 38.0f * k, pad = 10.0f * k, top = 84.0f * k;
            const int   most = std::max(static_cast<int>((h - top - 170.0f * k) / high), 1), across = std::max((a_total + 15) / 16, (a_total + most - 1) / most), down = std::max((a_total + across - 1) / std::max(across, 1), 1);
            const float wide = std::min(330.0f * k, (w - 40.0f * k) / static_cast<float>(std::max(across, 1))), all = wide * static_cast<float>(across) + pad * 2.0f;
            return { { (w - all) * 0.5f, top, (w + all) * 0.5f, top + high * static_cast<float>(down) + pad * 2.0f }, a_total, down, wide, high, pad };
        }
        // the title that opens it
        Area TitleAt(const std::string& a_title, float w, float k) { const float wide = Fonts::Width(a_title, 38.0f * k) + 130.0f * k; return { (w - wide) * 0.5f, 18.0f * k, (w + wide) * 0.5f, 76.0f * k }; }
        // a mark's pin stands on its place: the middle and the size of its head
        V2    PinHead(float a_x, float a_y, float a_half) { return { a_x, a_y - a_half * 1.9f }; }

        std::mutex                   frameLock;
        std::shared_ptr<const Frame> frame;

        struct State
        {
            bool           open = false, picture = false, under = false;  // under: the local map was over it
            Render::View   now, goal;
            float          vx = 0.0f, vy = 0.0f;
            float          spinYaw = 0.0f, spinTilt = 0.0f;
            bool           homing = false;  // on its way to homeX, homeY and the view it opens with
            bool           upright = false;
            float          homeX = 0.0f, homeY = 0.0f;
            std::vector<Mark> marks;
            std::vector<Aim>  aims;
            Home              home;
            Ask               ask;
            std::string       title;
            Clock::time_point last, openedAt;
            float          lastX = 0.0f, lastY = 0.0f, gainX = 1.0f, gainY = 1.0f, dragged = 0.0f;
            float          zoomV = 0.0f, homeVx = 0.0f, homeVy = 0.0f, yawV = 0.0f, tiltV = 0.0f, panX = 0.0f, panY = 0.0f;
            bool           onUi = false, turnOff = false;  // the button went down on the strip or the search
            std::uint64_t  visit = 0;
            float          shown = 0.0f, since = 0.0f;  // since: seconds with the picture there
            float          rest = 1.0f, ui = 1.0f;
            bool           closing = false, gone = false, gameMap = false, dirty = false;
            RE::ObjectRefHandle travel;                 // ...and there once it is closed
            std::vector<Frame::Kind> kinds;
            int            kindAt = -1;                 // the gamepad's
            int            found = -1;
            struct { bool open = false; float in = 0.0f; std::wstring text; std::vector<int> hits; int at = 0, first = 0; float back = 0.0f; } find;
            std::vector<std::wstring> keys;             // the marks' names, as they are looked for
            std::vector<Note> notes;
            struct { bool open = false; float in = 0.0f; RE::NiPoint3 at; int lit = 0; } pick;
            struct { bool open = false; float in = 0.0f; std::vector<const Making::Lying*> all; std::set<const Making::Lying*> quests; int at = 0; } lands;
            struct { const Making::Lying* to = nullptr; std::optional<RE::NiPoint3> at; float gone = 0.0f; } going;  // on the way to another world: first what is on this one fades
            std::optional<RE::NiPoint3> arrive;         // where to look there
            std::vector<std::pair<const Making::Lying*, RE::NiPoint3>> beyond;  // quest targets in the worlds not shown
            std::uint64_t  scene = 0;
            float          waited = 0.0f;
            const Making::Lying* stands = nullptr;      // the world the character is in
        } map;

        // ---- what the keys did since the last frame (main thread)
        struct
        {
            float               rawX = 0.0f, rawY = 0.0f;
            int                 wheel = 0;
            bool                left = false, pressed = false, released = false, right = false;
            bool                yes = false, no = false, reset = false, self = false;
            std::array<bool, 4> pan{};
            std::pair<float, float> leftStick{}, rightStick{};
            bool                in = false, out = false;  // the triggers
            bool                rightPressed = false, find = false, lands = false, back = false, toggle = false, strike = false;
            int                 up = 0, side = 0;  // in the list, along the strip
            std::wstring        typed;
            bool                pad = false;
        } input;

        bool                 focusQuest = false;  // opened from the journal
        bool                 passOnce = false;    // the next one is the game's own
        RE::UI::Create_t*    gameMap = nullptr;
        Clock::time_point    readyAt{};
        // the picture last shown, and the one of the world left: it goes as the next one comes (render thread)
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> lastPicture, still;
        std::shared_ptr<Frame>                           bye;  // the closed map as it was last seen (ByeMenu; frameLock)
        // the pictures' memory given back a while after the map is closed (unless it is open again)
        void RestLater()
        {
            static std::atomic_bool waiting = false;
            if (waiting.exchange(true)) return;
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::seconds(5));
                waiting = false;
                SKSE::GetTaskInterface()->AddUITask([] {
                    if (const auto ui = RE::UI::GetSingleton(); ui && !ui->IsMenuOpen(RE::MapMenu::MENU_NAME)) lastPicture.Reset(), still.Reset(), Render::Rest(true);
                });
            }).detach();
        }

        std::pair<float, float> Screen()
        {
            const auto size = RE::BSGraphics::Renderer::GetScreenSize();
            return { static_cast<float>(size.width), static_cast<float>(size.height) };
        }

        std::pair<float, float> Cursor(float w, float h)
        {
            const auto cursor = RE::MenuCursor::GetSingleton();
            if (!cursor) return { -1.0f, -1.0f };
            const auto& c = cursor->GetRuntimeData();
            return { c.cursorPosX * (c.screenWidthX > 1.0f ? w / c.screenWidthX : 1.0f), c.cursorPosY * (c.screenWidthY > 1.0f ? h / c.screenWidthY : 1.0f) };
        }

        bool LocalOver()
        {
            const auto ui = RE::UI::GetSingleton();
            return ui && ui->IsMenuOpen(kMiniMapLocal);
        }

        // put on the ground if it is far off it: only out of a small world drawn smaller on its parent's map. What stands in the
        // world itself is where it is, on a high rock too
        void Settled(RE::NiPoint3& a_at, RE::TESWorldSpace* a_world)
        {
            if (a_world && Making::On(a_world)) return;
            a_at.z = Render::Stand(a_at.x, a_at.y, a_at.z);
        }

        // ---- where the character is on the open world: inside, where they went in
        // False: in a world of its own, which the map has nothing to do with
        bool HereOf(RE::PlayerCharacter* a_player, Home& a_home)
        {
            const auto cell = a_player->GetParentCell();
            a_home.heading = a_player->GetAngleZ();
            const auto at = [&](RE::TESWorldSpace* a_world, RE::NiPoint3 a_at) {
                if (!a_world || !Making::ToMap(a_world, a_at)) return false;
                a_home.at = a_at;
                Settled(a_home.at, a_world);
                return a_home.there = true;
            };
            if (const auto world = cell && !cell->IsInteriorCell() ? a_player->GetWorldspace() : nullptr) return at(world, a_player->GetPosition()) || Making::Above(world);
            // the last place outside they were at, else where the place is known to lie
            const auto& info = a_player->GetPlayerRuntimeData();
            if ((info.exteriorPosition.x != 0.0f || info.exteriorPosition.y != 0.0f) && at(info.cachedWorldSpace, info.exteriorPosition)) return true;
            for (auto place = a_player->GetCurrentLocation(); place; place = place->parentLoc)
                if (const auto marker = place->worldLocMarker.get(); marker && at(marker->GetWorldspace(), marker->GetPosition())) return true;
            return !info.cachedWorldSpace || Making::Above(info.cachedWorldSpace);
        }

        // how the map was left (RememberPlace): only while the game runs, till another is loaded or the character is in another land
        struct
        {
            bool                  has = false;
            const Builder::Piece *world = nullptr, *stood = nullptr;  // the one shown alone (null: all), the character's
            Render::View          view;
        } leftAt;
        const Making::Lying* standsOn = nullptr;  // the land the character is in

        const Builder::Piece* Shown() { const auto one = Making::OnlyOne(); return one ? one->piece : nullptr; }
        bool                  Keeps() { return Settings::Get().place && leftAt.has && leftAt.stood == (standsOn ? standsOn->piece : nullptr); }

        // the land that is shown, where it is one alone: the one the character is in, or the one looked at last
        void ChooseLand()
        {
            const auto player = RE::PlayerCharacter::GetSingleton();
            const auto cell = player ? player->GetParentCell() : nullptr;
            const auto world = cell && !cell->IsInteriorCell() ? player->GetWorldspace() : player ? player->GetPlayerRuntimeData().cachedWorldSpace : nullptr;
            Making::Apart();
            const auto on = Making::Above(world);
            Making::Only((Settings::Get().otherLands == 1 && !(on && on->alone)) || Making::Worlds().empty() ? nullptr : on ? on : &Making::Worlds().front());
            standsOn = on;
            if (Settings::Get().otherLands == 2 && Keeps() && leftAt.world)
                for (const auto& one : Making::Worlds()) if (one.piece == leftAt.world && Making::Listed(one)) Making::Only(&one);
        }

        bool Choosing() { return Settings::Get().otherLands == 2 && Making::OnlyOne(); }  // one world at a time, any of them
        bool AsInGame() { return Settings::Get().otherLands != 2 && Making::OnlyOne(); }  // one alone, the others by the arrow markers

        // ---- the icons other mods give to markers (CoMAP's files): read once, when the game's data is there
        std::map<RE::FormID, int> given;
        std::set<int>             ways;  // of the icons: the arrows from one map to another
        std::vector<Comap::Icon>  others;

        void ReadGiven()
        {
            const auto  data = RE::TESDataHandler::GetSingleton();
            Comap::Book book;
            int         files = 0;
            for (const auto file : data->files) {  // in the game's order, as the framework does it
                if (!file || file->GetCompileIndex() == 0xFF) continue;
                std::string name(file->GetFilename());
                name = "Data/MapMarkers/" + name.substr(0, name.rfind('.')) + ".json";
                std::ifstream in(name, std::ios::binary);
                if (!in) continue;
                const std::string text(std::istreambuf_iterator<char>(in), {});
                if (Comap::Read(text, book)) ++files; else logger::warn("icons: {} is not understood", name);
            }
            if (!files) return;
            others = Comap::Number(book, Markers::kGame, Markers::kTypes, [&](const Comap::Told& a_told) { return data->LookupFormID(a_told.form, a_told.plugin); }, given);
            // a kind is shown on the strip with the icon that most of its markers have
            for (const auto& icon : others) if (icon.name.find("TravelIcon") != std::string::npos) ways.insert(icon.type);
            std::array<int, Markers::kTypes> used{};
            std::array<int, Kinds::kMost>    best{};
            for (const auto& [form, type] : given) ++used[static_cast<std::size_t>(type)];
            for (const auto& icon : others) {
                const int  named = icon.name.starts_with("LocalVanilla") ? Kinds::Of(std::atoi(icon.name.c_str() + 12)) : Comap::Kind(icon.name);
                const bool number = icon.name.size() > 4 && icon.name.starts_with("BS") && icon.name[2] >= '0' && icon.name[2] <= '9';  // (no name to go by)
                const int  kind = named >= 0 || number ? named : Kinds::Another(icon.name), many = used[static_cast<std::size_t>(icon.type)];
                Kinds::Set(icon.type, kind);
                if (kind > Kinds::kQuests && (kind >= Kinds::kCount || !Kinds::kAll[kind].types.size()) && many > best[static_cast<std::size_t>(kind)]) best[static_cast<std::size_t>(kind)] = many, Kinds::Pictures()[static_cast<std::size_t>(kind)] = icon.type;
            }
            logger::info("icons: {} files of other mods: {} markers, {} icons", files, given.size(), others.size());
        }

        // a way from one map to another. CoMAP puts its own numbers in place of the game's, so its icons tell; some are drawn as
        // the land they lead to, and called like it
        bool IsWay(int a_type, std::string_view a_name)
        {
            if (a_type == static_cast<int>(RE::MARKER_TYPE::kDLC02ToSkyrim) || a_type == static_cast<int>(RE::MARKER_TYPE::kDLC02ToSolstheim) || ways.contains(a_type)) return true;
            if (Kinds::Of(a_type) != 55 || a_type < Markers::kGame) return false;
            return std::ranges::any_of(Making::Worlds(), [&](const auto& w) { return a_name == Making::Name(w) || (w.world->GetFullName() && a_name == w.world->GetFullName()); });
        }

        int TypeOf(const RE::TESObjectREFR& a_ref, int a_type)
        {
            if (const auto it = given.find(a_ref.GetFormID()); it != given.end()) return it->second;
            return a_type < Markers::kGame ? a_type : static_cast<int>(RE::MARKER_TYPE::kLandmark);  // (a number only another mod knows)
        }

        // where something out in the open lies on the map
        std::optional<RE::NiPoint3> Where(RE::TESObjectREFR* a_ref, bool a_any = false)
        {
            const auto cell = a_ref ? a_ref->GetParentCell() : nullptr;
            const auto world = a_ref && !(cell && cell->IsInteriorCell()) ? a_ref->GetWorldspace() : nullptr;
            auto       at = a_ref ? a_ref->GetPosition() : RE::NiPoint3{};
            if (!world || !Making::ToMap(world, at, a_any)) return std::nullopt;
            return at;
        }

        // ---- text looked for: small letters, the one e for both
        std::wstring Wide(std::string_view a_text)
        {
            std::wstring out(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, a_text.data(), static_cast<int>(a_text.size()), nullptr, 0)), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, a_text.data(), static_cast<int>(a_text.size()), out.data(), static_cast<int>(out.size()));
            return out;
        }
        std::string Narrow(std::wstring_view a_text)
        {
            std::string out(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, a_text.data(), static_cast<int>(a_text.size()), nullptr, 0, nullptr, nullptr)), '\0');
            WideCharToMultiByte(CP_UTF8, 0, a_text.data(), static_cast<int>(a_text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
            return out;
        }
        std::wstring Folded(std::wstring a_text)
        {
            CharLowerBuffW(a_text.data(), static_cast<DWORD>(a_text.size()));
            std::ranges::replace(a_text, L'\x451', L'\x435');
            return a_text;
        }
        // the same keys on the other of the two keyboards, English and Russian: typed without switching it
        std::wstring OtherKeys(std::wstring a_text)
        {
            constexpr std::wstring_view en = L"qwertyuiop[]asdfghjkl;'zxcvbnm,.`", ru = L"\x439\x446\x443\x43A\x435\x43D\x433\x448\x449\x437\x445\x44A\x444\x44B\x432\x430\x43F\x440\x43E\x43B\x434\x436\x44D\x44F\x447\x441\x43C\x438\x442\x44C\x431\x44E\x451";
            static_assert(en.size() == ru.size());
            for (auto& c : a_text) {
                if (const auto i = en.find(c); i != en.npos) c = ru[i];
                else if (const auto j = ru.find(c); j != ru.npos) c = en[j];
            }
            return a_text;
        }
        // what a key types on the keyboard as it is set in Windows
        std::wstring Typed(std::uint32_t a_key)
        {
            const auto layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
            const auto scan = a_key & 0x7F;
            const auto key = MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK_EX, layout);
            if (!key || (a_key & 0x80)) return {};
            BYTE state[256]{};
            if (GetAsyncKeyState(VK_CONTROL) < 0 || GetAsyncKeyState(VK_MENU) < 0) return {};
            if (GetAsyncKeyState(VK_SHIFT) < 0) state[VK_SHIFT] = 0x80;
            if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 1;
            wchar_t    out[8]{};
            const int  n = ToUnicodeEx(key, scan, state, out, 8, 4, layout);  // 4: the keyboard's own state left alone
            std::wstring text(out, static_cast<std::size_t>(std::max(n, 0)));
            std::erase_if(text, [](wchar_t c) { return c < 32; });
            return text;
        }

        bool Away(const Mark& a_mark) { return a_mark.world && !Making::Shows(*a_mark.world); }  // in a world that is not shown: only the search knows of it

        void CountKinds()
        {
            std::array<int, Kinds::kMost> count{};
            for (const auto& m : map.marks) if ((m.known || Settings::Get().heard) && !Away(m)) ++count[static_cast<std::size_t>(m.kind)];
            map.kinds.clear();
            for (const int i : Kinds::Order()) if (count[static_cast<std::size_t>(i)] || (i == Kinds::kQuests && Settings::Get().quests)) map.kinds.push_back({ i, count[static_cast<std::size_t>(i)], true });
            map.kindAt = -1;
        }

        void GatherNotes()
        {
            const auto were = std::exchange(map.notes, {});
            for (const auto& n : Notes::All()) {
                auto at = n.at;
                if (!Making::ToMap(RE::TESForm::LookupByID<RE::TESWorldSpace>(n.world), at)) continue;
                at.z = Render::Ground(at.x, at.y);
                const auto it = std::ranges::find(were, n.id, &Note::id);
                map.notes.push_back({ n.id, at, n.kind >= 0 && n.kind < Kinds::Total() && n.kind != Kinds::kQuests ? n.kind : std::clamp(n.kind, Notes::kPins, Notes::kPins + Notes::kColours - 1), it != were.end() ? it->in : 0.0f });
            }
            for (const auto& b : were) if (b.in > 0.0f && std::ranges::find(map.notes, b.id, &Note::id) == map.notes.end()) map.notes.push_back(b), map.notes.back().going = true;
        }

        void GatherMarks(RE::PlayerCharacter* a_player)
        {
            const bool any = Choosing();
            map.marks.clear();
            const auto crossed = Notes::Crossed();
            // the places a marker stands for: they are what is cleared
            std::unordered_set<RE::FormID> cleared;
            for (const auto place : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::BGSLocation>())
                if (place && place->IsCleared()) if (const auto marker = place->worldLocMarker.get()) cleared.insert(marker->GetFormID());
            std::unordered_set<RE::FormID> seen;
            const auto                     take = [&](RE::TESObjectREFR* a_ref) {
                const auto extra = a_ref ? a_ref->extraList.GetByType<RE::ExtraMapMarker>() : nullptr;
                const auto data = extra ? extra->mapData : nullptr;
                if (!data || a_ref->IsDisabled() || !seen.insert(a_ref->GetFormID()).second) return;
                const auto at = Where(a_ref, any);
                if (!at) return;
                // the ways from one map to another: here it is all one
                using Type = RE::MARKER_TYPE;
                const auto type = data->type.get();
                if (!AsInGame() && IsWay(TypeOf(*a_ref, static_cast<int>(type)), data->locationName.GetFullName() ? data->locationName.GetFullName() : "")) return;
                const auto lies = Making::Above(a_ref->GetWorldspace());
                if (!data->flags.any(RE::MapMarkerData::Flag::kVisible)) {
                    // the game tells of Skyrim's capitals from the start, of the other lands only once one is there: their chief places
                    // the same way as those, or more if asked for
                    const int  want = Settings::Get().unknown;
                    const bool away = !AsInGame() && lies != &Making::Worlds().front(), chief = away && (Capital(static_cast<int>(type)) || (type >= Type::kDLC02MiraakTemple && static_cast<int>(type) < Markers::kGame) || (lies && lies->piece->group > 1)) && !(lies && lies->minor);
                    if (data->flags.any(RE::MapMarkerData::Flag::kShowAllHidden) || !(want >= 3 || (want == 2 && away) || (want == 1 && chief))) return;
                }
                Mark m;
                m.ref = a_ref->CreateRefHandle();
                m.id = a_ref->GetFormID();
                m.at = *at;
                m.world = lies;
                const auto name = data->locationName.GetFullName();
                m.name = name ? name : "";
                m.type = TypeOf(*a_ref, static_cast<int>(data->type.get()));
                m.kind = Kinds::Of(m.type);
                m.known = data->flags.any(RE::MapMarkerData::Flag::kCanTravelTo);
                if (const auto place = a_ref->extraList.GetByType<RE::ExtraLocation>(); place && place->location) m.cleared = place->location->IsCleared();
                m.cleared = m.cleared || cleared.contains(m.id);
                if (const auto it = crossed.find(m.id); it != crossed.end()) m.own = it->second;
                m.struck = m.Struck() ? 1.0f : 0.0f;
                if (m.type > 0) map.marks.push_back(std::move(m));
            };
            // the walled cities and small worlds that lie in one of those are looked through as well: Atlas has markers there
            for (const auto world : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESWorldSpace>()) {
                const auto on = world ? Making::Above(world) : nullptr;
                const auto cell = on && (any ? Making::Listed(*on) : Making::Shows(*on)) ? world->persistentCell : nullptr;
                if (!cell) continue;
                std::vector<RE::NiPointer<RE::TESObjectREFR>> refs;
                cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
                    if (a_ref && a_ref->extraList.HasType<RE::ExtraMapMarker>()) refs.emplace_back(a_ref);
                    return RE::BSContainer::ForEachResult::kContinue;
                });
                for (const auto& ref : refs) take(ref.get());
            }
            for (const auto& handle : a_player->GetPlayerRuntimeData().currentMapMarkers) {
                const auto ref = handle.get();
                if (ref) take(ref.get());
            }
            // the cities on top, the undiscovered under all
            const auto rank = [](const Mark& m) { return (m.known ? 2 : 0) + (Capital(m.type) ? 3 : m.type >= 35 && m.type <= 52 ? 2 : m.type <= 3 ? 1 : 0); };
            std::ranges::stable_sort(map.marks, {}, rank);
            map.keys.clear();
            for (const auto& m : map.marks) map.keys.push_back(Folded(Wide(m.name)));
            CountKinds();
        }

        void GatherAims(RE::PlayerCharacter* a_player)
        {
            const auto were = std::exchange(map.aims, {});
            map.beyond.clear(), map.lands.quests.clear();
            if (Settings::Get().quests) {
                std::vector<std::pair<RE::TESQuest*, RE::TESQuestTarget*>> targets;
                {
                    RE::BSSpinLockGuard guard(a_player->GetQuestTargetsLock());
                    for (const auto& [quest, list] : a_player->GetQuestTargets()) {
                        if (!quest || !list || !quest->IsActive() || (quest->GetType() == RE::QUEST_DATA::Type::kMiscellaneous && !Settings::Get().miscShown)) continue;
                        for (const auto target : *list) if (target) targets.emplace_back(quest, target);
                    }
                }
                for (const auto& [quest, target] : targets) {
                    RE::ObjectRefHandle handle;
                    target->GetTargetRef(handle, false, quest);
                    const auto held = handle.get();
                    const auto look = [&](bool a_any) {
                        auto at = Where(held.get(), a_any);
                        if (at) return at;
                        // in there: the last door of the way to it that stands out here, else its place's own marker
                        for (const auto& link : target->teleportPath.teleportRefs) if (const auto there = Where(link.ref, a_any)) at = there;
                        const auto cell = !at && held ? held->GetParentCell() : nullptr;
                        for (auto place = cell ? cell->GetLocation() : nullptr; place && !at; place = place->parentLoc)
                            if (const auto marker = place->worldLocMarker.get()) at = Where(marker.get(), a_any);
                        return at;
                    };
                    auto at = look(false);
                    if (!at) {
                        if (const auto far_ = Choosing() ? look(true) : std::nullopt)
                            if (const auto world = Making::Under(*far_)) map.beyond.emplace_back(world, *far_), map.lands.quests.insert(world);
                        continue;
                    }
                    if (Choosing()) map.lands.quests.insert(Making::OnlyOne());
                    at->z = Render::Stand(at->x, at->y, at->z);
                    map.aims.push_back({ *at, QuestText::Name(quest, target) });
                }
            }
            if (const auto marker = a_player->GetInfoRuntimeData().playerMapMarker.get(); marker && !marker->IsDisabled()) {
                if (auto at = Where(marker.get())) {
                    at->z = Render::Ground(at->x, at->y);
                    map.aims.push_back({ *at, T(S::Destination), true });
                }
            }
            // the ones there already do not come anew; the ones that are no more go softly
            for (const auto& b : were) {
                const auto it = b.going ? map.aims.end() : std::ranges::find_if(map.aims, [&](const Aim& a) { return !a.going && a.own == b.own && a.name == b.name && std::hypot(a.at.x - b.at.x, a.at.y - b.at.y) < 1.0f; });
                if (it != map.aims.end()) it->in = b.in;
                else if (b.in > 0.0f) map.aims.push_back(b), map.aims.back().going = true;
            }
        }

        // ---- the game's own destination, put and taken off as the game does it. The functions' places in the game: from
        // Local Map Upgrade by alexsylex (MIT)
        void SetDestination(RE::PlayerCharacter* a_player, const RE::NiPoint3& a_at, RE::TESWorldSpace* a_world)
        {
            static REL::Relocation<void (*)(RE::PlayerCharacter*, const RE::NiPoint3&, const RE::TESForm*)>         set{ RELOCATION_ID(39458, 40535) };
            static REL::Relocation<void (*)(RE::PlayerCharacter*, RE::TESObjectREFR*, RE::TeleportPath*, bool)> path{ RELOCATION_ID(39441, 40517) };
            set(a_player, a_at, a_world);
            const auto& info = a_player->GetInfoRuntimeData();
            const auto  marker = info.playerMapMarker.get();
            if (marker && info.playerMarkerPath) path(a_player, marker.get(), info.playerMarkerPath, true);
        }

        void RemoveDestination(RE::PlayerCharacter* a_player)
        {
            static REL::Relocation<void (*)(RE::PlayerCharacter*)> remove{ RELOCATION_ID(39459, 40536) };
            remove(a_player);
        }

        // ---- fast travel, with the game's own rules and words
        std::string GameText(const char* a_setting)
        {
            const auto all = RE::GameSettingCollection::GetSingleton();
            const auto s = all ? all->GetSetting(a_setting) : nullptr;
            const auto text = s && s->GetType() == RE::Setting::Type::kString ? s->GetString() : nullptr;
            return text && *text ? text : T(S::CannotTravel);
        }

        // Game.IsFastTravelEnabled: scripts switch it off (Survival Mode, quests)
        bool ScriptsAllow()
        {
            using Fn = bool (*)(RE::StaticFunctionTag*);
            static const Fn fn = []() -> Fn {
                const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
                RE::BSTSmartPointer<RE::BSScript::ObjectTypeInfo> type;
                if (!vm || !vm->GetScriptObjectType1("Game", type) || !type) return nullptr;
                for (std::uint32_t i = 0; i < type->GetNumGlobalFuncs(); ++i) {
                    const auto& f = type->GetGlobalFuncIter()[i].func;
                    if (!f || !f->GetIsNative() || _stricmp(f->GetName().c_str(), "IsFastTravelEnabled") != 0) continue;
                    const auto at = *reinterpret_cast<const std::uintptr_t*>(reinterpret_cast<const std::byte*>(f.get()) + sizeof(RE::BSScript::NF_util::NativeFunctionBase));
                    const auto text = REL::Module::get().segment(REL::Segment::textx);
                    if (at >= text.address() && at < text.address() + text.size()) return reinterpret_cast<Fn>(at);
                }
                logger::warn("travel: Game.IsFastTravelEnabled is not where it is looked for: scripts' word on it is not known");
                return nullptr;
            }();
            return !fn || fn(nullptr);
        }

        std::string WhyNot(RE::PlayerCharacter* a_player, const Mark& a_to)  // empty: they may
        {
            const auto cell = a_player->GetParentCell();
            const auto world = a_player->GetWorldspace();
            const auto lists = RE::ProcessLists::GetSingleton();
            if (!cell || a_player->IsDead()) return T(S::CannotTravel);
            if (!ScriptsAllow()) return GameText("sNoFastTravelScriptBlock");
            if (cell->IsInteriorCell() ? !cell->cellFlags.any(RE::TESObjectCELL::Flag::kCanTravelFromHere) : world && world->flags.any(RE::TESWorldSpace::Flag::kCantFastTravel)) return GameText("sNoFastTravelCell");
            if (!Settings::Get().travelWorlds && Making::Above(world ? world : a_player->GetPlayerRuntimeData().cachedWorldSpace) != a_to.world) return T(S::OtherWorld);
            if (a_player->IsInCombat()) return GameText("sNoFastTravelCombat");
            if (lists && lists->AreHostileActorsNear(nullptr)) return GameText("sNoFastTravelHostileActorsNear");
            if (a_player->IsOverEncumbered() && !a_player->IsOnMount()) return GameText("sNoFastTravelOverencumbered");
            if (a_player->IsInMidair()) return GameText("sNoFastTravelInAir");
            return {};
        }

        bool ready = false;  // the world stands still already: the map may open

        void Still(bool a_on)  // the world behind the map stands still, undrawn (StillMenu)
        {
            if (const auto queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(kStill, a_on ? RE::UI_MESSAGE_TYPE::kShow : RE::UI_MESSAGE_TYPE::kHide, nullptr);
        }

        void Close()  // in the next Update
        {
            map.closing = true;
        }
        void CloseNow()
        {
            if (const auto queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(RE::MapMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
        }

        void Travel(RE::TESObjectREFR* a_marker)
        {
            // where one comes out: the marker's own spot beside it
            const auto to = a_marker->GetLinkedRef(nullptr) ? a_marker->GetLinkedRef(nullptr) : a_marker;
            const auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
            if (!vm) return;
            logger::info("travel: to {:08X} by {:08X}", to->GetFormID(), a_marker->GetFormID());
            RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
            vm->DispatchStaticCall("Game", "FastTravel", RE::MakeFunctionArguments(static_cast<RE::TESObjectREFR*>(to)), none);
        }

        // ---- the light
        SunGlide sun;
        void     TakeLook(Render::Look& a_look)
        {
            const auto& s = Settings::Get();
            a_look.smooth = s.smooth, a_look.shadows = s.shadows, a_look.roads = s.roadsShown ? s.roads : 0.0f, a_look.trees = s.trees, a_look.plants = s.plants, a_look.water = s.water, a_look.sea = s.sea, a_look.materials = s.materials, a_look.colours = s.colours, a_look.moods = s.moods;
            if (s.waterTint) {
                constexpr int kTints[]{ 0x20405F, 0x44708C, 0x285C5E, 0x34543F, 0x4A5157, 0x14181F };
                const int     c = s.waterTint >= 7 ? s.waterOwn : kTints[s.waterTint - 1];
                a_look.tint[0] = static_cast<float>(c >> 16 & 255) / 255.0f, a_look.tint[1] = static_cast<float>(c >> 8 & 255) / 255.0f, a_look.tint[2] = static_cast<float>(c & 255) / 255.0f, a_look.tint[3] = 1.0f;
            }
            const auto sky = RE::Sky::GetSingleton();
            if (!s.followSun || !sky || sky->mode.get() != RE::Sky::Mode::kFull) return;  // (inside: day)
            // towards the game's sun, never lower than 45 degrees (or all lies in the shade) nor higher than 70 (or nothing
            // throws one); at night a light like the moon's
            std::array<float, 3> to{ -0.4511f, 0.5514f, 0.7018f };
            if (const auto disc = sky->sun; disc && sky->root && disc->sunBaseNode) {
                const auto  d = disc->sunBaseNode->world.translate - sky->root->world.translate;
                const float away = d.Length(), flat = std::hypot(d.x, d.y);
                if (std::isfinite(away) && away > 1.0f && d.z > away * 0.02f && flat > away * 0.01f) {
                    const float up = std::clamp(std::atan2(d.z, flat), 0.7854f, 1.2217f);
                    to = { d.x / flat * std::cos(up), d.y / flat * std::cos(up), std::sin(up) };
                }
            }
            float rise[2]{ 5.0f, 8.0f }, set[2]{ 17.5f, 20.0f };
            if (const auto climate = sky->currentClimate) {
                const auto& t = climate->timing;  // in tens of minutes
                if (t.sunrise.begin < t.sunrise.end && t.sunrise.end < t.sunset.begin && t.sunset.begin < t.sunset.end) rise[0] = t.sunrise.begin / 6.0f, rise[1] = t.sunrise.end / 6.0f, set[0] = t.sunset.begin / 6.0f, set[1] = t.sunset.end / 6.0f;
            }
            const float hour = sky->currentGameHour, night = 1.0f - std::clamp(std::min((hour - rise[0]) / (rise[1] - rise[0]), (set[1] - hour) / (set[1] - set[0])), 0.0f, 1.0f);
            // as it stood when the map was opened, and as before if it has hardly gone on since: its shadows are drawn once
            static std::array<float, 3> held{};
            static float                dusk = -1.0f;
            static std::uint64_t        seen = 0;
            if (const bool first = std::exchange(seen, map.visit) != map.visit; first && (held[0] * to[0] + held[1] * to[1] + held[2] * to[2] < 0.9990f || std::abs(night - dusk) > 0.03f || ((night <= 0.0f || night >= 1.0f) && night != dusk))) held = to, dusk = night;
            std::copy(held.begin(), held.end(), a_look.sun);
            a_look.night = dusk;
        }

        // the weather over the map: the game's round the character, one passing into the next as there; elsewhere a calm one
        void TakeWeather(Render::Weather& a_to, float a_night)
        {
            const auto& s = Settings::Get();
            a_to.on = s.weather && (s.clouds || s.mist || s.rain), a_to.much = s.weatherMuch;
            a_to.calmClouds = s.clouds ? 0.40f : 0.0f, a_to.calmMist = s.mist ? 0.35f : 0.0f;
            a_to.clouds = a_to.calmClouds, a_to.mist = a_to.calmMist;
            const auto sky = RE::Sky::GetSingleton();
            if (!a_to.on || !sky || sky->mode.get() != RE::Sky::Mode::kFull || !sky->currentWeather || !map.home.there) return;  // (inside: calm everywhere)
            a_to.here = true, a_to.x = map.home.at.x, a_to.y = map.home.at.y;
            if (std::isfinite(sky->windSpeed)) a_to.wind = std::clamp(sky->windSpeed, 0.0f, 1.0f);
            float      clouds = 0.0f, mist = 0.0f, rain = 0.0f, snow = 0.0f;
            const auto add = [&](const RE::TESWeather* a_one, float a_part) {
                if (!a_one || a_part <= 0.0f) return;
                using Flag = RE::TESWeather::WeatherDataFlag;
                const auto  flags = a_one->data.flags;
                const bool  wet = flags.any(Flag::kRainy), white = flags.any(Flag::kSnow), grey = flags.any(Flag::kCloudy);
                const float far_ = std::lerp(a_one->fogData.dayFar, a_one->fogData.nightFar, a_night);
                // a weather one cannot see far in is a misty one
                const float thick = far_ > 0.0f ? std::clamp((45000.0f - far_) / 35000.0f, 0.0f, 1.0f) : 0.0f;
                clouds += a_part * (wet ? 0.75f : white ? 0.68f : grey ? 0.60f : 0.36f);
                mist += a_part * std::max(wet ? 0.55f : white ? 0.45f : grey ? 0.45f : 0.30f, thick * 0.95f);
                rain += wet ? a_part : 0.0f, snow += white && !wet ? a_part : 0.0f;
            };
            const float now = sky->lastWeather && std::isfinite(sky->currentWeatherPct) ? std::clamp(sky->currentWeatherPct, 0.0f, 1.0f) : 1.0f;
            add(sky->currentWeather, now), add(sky->lastWeather, 1.0f - now);
            if (s.clouds) a_to.clouds = clouds;
            if (s.mist) a_to.mist = mist;
            if (s.rain) a_to.rain = rain, a_to.snow = snow;
        }

        // ---- moving about
        float MostRange(float a_w, float a_h)
        {
            float box[4];
            if (!Render::Box(box)) return 200000.0f;
            return std::max((box[3] - box[1]) * 0.5f, (box[2] - box[0]) * 0.5f * a_h / a_w) * 1.04f;
        }

        // the view set on the ground under the screen's middle: it looks the same, and turns about what is seen there
        void Ground(Render::View& v)
        {
            const float st = std::max(std::sin(v.tilt), 0.05f), ct = std::cos(v.tilt);
            for (int i = 0; i < 6; ++i) {
                const float z = Render::Ground(v.x, v.y), down = v.z - z;
                v.x += std::sin(v.yaw) * ct / st * down, v.y += std::cos(v.yaw) * ct / st * down, v.z = z;
                if (std::abs(down) < 5.0f) break;
            }
        }

        // where the look through a point of the screen meets the ground
        RE::NiPoint3 GroundUnder(const Render::View& v, float a_sx, float a_sy)
        {
            auto  at = v;
            float x, y;
            v.ToGround(a_sx, a_sy, x, y);
            at.x = x, at.y = y;
            Ground(at);
            return { at.x, at.y, at.z };
        }

        void Open(RE::PlayerCharacter* a_player, float w, float h)
        {
            const auto&         s = Settings::Get();
            const float         gainX = map.gainX, gainY = map.gainY;
            map = {};
            map.gainX = gainX, map.gainY = gainY;
            const bool pad = input.pad;
            input = {};
            input.pad = pad;
            if (!HereOf(a_player, map.home)) return;
            static std::uint64_t visits = 0;
            map.open = true, map.visit = ++visits;
            map.last = map.openedAt = Clock::now();
            std::tie(map.lastX, map.lastY) = Cursor(w, h);
            GatherMarks(a_player);
            if (Choosing()) {
                map.stands = standsOn;
                for (const auto& world : Making::Worlds()) if (const auto name = Making::Name(world); Making::Listed(world) && name && *name) map.lands.all.push_back(&world);
                // the game's own first, as they stand; those of mods by name
                const auto theirs = std::ranges::stable_partition(map.lands.all, [](const auto a) { const std::string_view from = a->piece->plugin; return from == "Skyrim.esm" || from == "Dawnguard.esm" || from == "Dragonborn.esm"; });
                std::ranges::stable_sort(theirs, [](const auto a, const auto b) { return _stricmp(Making::Name(*a), Making::Name(*b)) < 0; });
            }
            logger::info("map: opened, {} places on it, {}", map.marks.size(), map.home.there ? "the character on it" : "the character elsewhere");
            map.now.width = w, map.now.height = h, map.now.tilt = s.tilt * kDeg, map.now.range = s.range, map.now.yaw = 0.0f;
        }

        // to another world, and a place there: what is on this one goes, then the next is brought in under its last picture
        constexpr float kGoes = 0.5f, kComes = 0.55f;  // seconds the marks take, each
        float           Soft(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

        void GoTo(const Making::Lying* a_world, std::optional<RE::NiPoint3> a_at)
        {
            if (!a_world || Making::Shows(*a_world)) return;
            map.going = { a_world, a_at, 0.0f };
            Making::Ahead(a_world);  // read while what is here goes
            map.homing = false, map.spinYaw = map.spinTilt = map.panX = map.panY = 0.0f;
        }

        void Leave(RE::PlayerCharacter* a_player)
        {
            const auto to = std::exchange(map.going, {});
            Making::Only(to.to);
            logger::info("map: to {}", Making::Name(*to.to));
            map.arrive = to.at, map.title = Making::Name(*to.to);
            map.picture = false, map.since = map.waited = 0.0f, ++map.scene;
            map.vx = map.vy = map.zoomV = map.homeVx = map.homeVy = map.yawV = map.tiltV = 0.0f, map.homing = map.upright = false;
            map.aims.clear(), map.notes.clear(), map.home = {};
            for (auto& m : map.marks) m.in = m.hot = 0.0f;
            HereOf(a_player, map.home);
            CountKinds();
        }

        // the world is in: on the character, or on the quest asked for
        void Settle(RE::PlayerCharacter* a_player)
        {
            map.picture = true;
            HereOf(a_player, map.home);
            // (many markers hang high over their places, and those of small worlds that lie on another's map have that one's place, not its height)
            for (auto& m : map.marks) if (!Away(m)) m.at.z = Render::Stand(m.at.x, m.at.y, m.at.z);
            GatherAims(a_player), GatherNotes();
            RE::NiPoint3 at = map.home.there ? map.home.at : RE::NiPoint3{ 8000.0f, 14000.0f, 0.0f };  // Skyrim's middle
            if (float box[4]; !map.home.there && Making::OnlyOne() && Render::Box(box)) at = { (box[0] + box[2]) * 0.5f, (box[1] + box[3]) * 0.5f, 0.0f };
            const bool quest = std::exchange(focusQuest, false), back = !quest && !map.scene && Keeps() && leftAt.world == Shown();
            if (quest)
                if (const auto it = std::ranges::find_if(map.aims, [](const Aim& a) { return !a.own && !a.going; }); it != map.aims.end()) at = it->at;
                else if (!map.beyond.empty()) GoTo(map.beyond.front().first, map.beyond.front().second);
            if (map.scene) {
                map.now.yaw = 0.0f, map.now.range = map.home.there && !map.arrive ? Settings::Get().range : 1.0e9f;  // (another world: all of it, or near the place asked for)
                if (map.arrive) at = *map.arrive, map.now.range = 26000.0f;
                map.arrive.reset();
            }
            map.now.range = std::clamp(map.now.range, 1500.0f, MostRange(map.now.width, map.now.height));
            map.now.x = at.x, map.now.y = at.y, map.now.z = Render::Ground(at.x, at.y);
            if (back) {
                const float w = map.now.width, h = map.now.height;
                map.now = leftAt.view, map.now.width = w, map.now.height = h, map.now.range = std::clamp(map.now.range, 1500.0f, MostRange(w, h));
            }
            map.goal = map.now;
        }

        constexpr float kIcon = 31.0f;  // half an icon, px at 1080
        float IconHalf(const Render::View& v, float k) { return kIcon * k * Settings::Get().iconSize * (Settings::Get().sameSize ? 0.9f : std::clamp(1.25f - v.range / 160000.0f, 0.45f, 1.2f)) * std::clamp(1.0f - (v.range - 200000.0f) / 520000.0f, 0.55f, 1.0f) * 0.62f; }  // (smaller over the whole of a map with many lands)

        // the question's box and its buttons
        struct AskBox { float x0, y0, x1, y1, bx[2][2], by0, by1; int buttons; };
        AskBox BoxOf(const Ask& a_ask, float w, float h, float k)
        {
            const float wide = std::max(Fonts::Width(a_ask.text, 26.0f * k) + 80.0f * k, 420.0f * k), high = 138.0f * k, cx = w * 0.5f, y0 = h * 0.72f, half = 150.0f * k, gap = 14.0f * k;
            AskBox      b{ cx - wide * 0.5f, y0, cx + wide * 0.5f, y0 + high, {}, y0 + high - 56.0f * k, y0 + high - 16.0f * k, a_ask.what == Ask::What::kTell ? 1 : 2 };
            if (b.buttons == 1) b.bx[0][0] = cx - half * 0.5f, b.bx[0][1] = cx + half * 0.5f;
            else b.bx[0][0] = cx - gap * 0.5f - half, b.bx[0][1] = cx - gap * 0.5f, b.bx[1][0] = cx + gap * 0.5f, b.bx[1][1] = cx + gap * 0.5f + half;
            return b;
        }

        void Answer(RE::PlayerCharacter* a_player, bool a_yes)
        {
            const auto ask = std::exchange(map.ask, {});
            RE::PlaySound(a_yes ? "UIMenuOK" : "UIMenuCancel");
            if (!a_yes) return;
            switch (ask.what) {
            case Ask::What::kTravel:
                map.travel = ask.to;
                Close();
                break;
            case Ask::What::kDelete:
                Notes::Remove(ask.note);
                GatherNotes();
                break;
            case Ask::What::kUnmark:
                RemoveDestination(a_player);
                GatherAims(a_player);
                break;
            default:
                break;
            }
        }

        // one chosen out of the box of marks
        void Put(RE::PlayerCharacter* a_player, int a_pick)
        {
            map.pick.open = false, map.pick.lit = a_pick;
            const int kind = PickKind(a_pick);
            auto      at = map.pick.at;
            const auto on = Making::FromMap(at);
            if (!on) return;
            if (kind < 0) SetDestination(a_player, at, on->world), GatherAims(a_player);
            else Notes::Add(on->world->GetFormID(), at, kind), GatherNotes();
            RE::PlaySound("UIMenuOK");
        }

        // pressed on the map at a point of the screen
        void Press(RE::PlayerCharacter* a_player, int a_mark, int a_aim, int a_note, float a_x, float a_y)
        {
            Ask ask;
            if (a_note >= 0) {
                ask.what = Ask::What::kDelete, ask.text = T(S::OwnMarkOff), ask.note = map.notes[static_cast<std::size_t>(a_note)].id;
            } else if (a_mark >= 0) {
                const auto& m = map.marks[static_cast<std::size_t>(a_mark)];
                ask.to = m.ref;
                if (!m.known) ask.what = Ask::What::kTell, ask.text = GameText("sNoFastTravelUndiscovered");
                else if (auto why = WhyNot(a_player, m); !why.empty()) ask.what = Ask::What::kTell, ask.text = std::move(why);
                else ask.what = Ask::What::kTravel, ask.text = std::vformat(T(S::Travel), std::make_format_args(m.name));
            } else if (a_aim >= 0 && map.aims[static_cast<std::size_t>(a_aim)].own) {
                ask.what = Ask::What::kUnmark, ask.text = T(S::MarkOff);
            } else if (a_aim < 0) {
                const auto place = GroundUnder(map.now, a_x, a_y);
                if (auto at = place; !Making::FromMap(at)) return;
                map.pick.open = true, map.pick.at = place, input.side = input.up = 0;
                RE::PlaySound("UIMenuFocus");
                return;
            } else {
                return;
            }
            map.ask = std::move(ask);
            RE::PlaySound("UIMenuFocus");
        }

        // ---- the search
        void Search()
        {
            auto& f = map.find;
            f.hits.clear(), f.at = f.first = 0;
            const auto text = Folded(f.text), other = OtherKeys(text);  // (what is typed stays as it is)
            const auto has = [&](const std::wstring& a_key, bool a_first) { return a_first ? a_key.starts_with(text) || a_key.starts_with(other) : a_key.find(text) != a_key.npos || a_key.find(other) != a_key.npos; };
            for (int i = 0; i < static_cast<int>(map.marks.size()); ++i)
                if (const auto& m = map.marks[static_cast<std::size_t>(i)]; !m.name.empty() && (m.known || Settings::Get().heard) && has(map.keys[static_cast<std::size_t>(i)], false)) f.hits.push_back(i);
            // those that begin with it first, then by name
            std::ranges::stable_sort(f.hits, [&](int a, int b) {
                const auto &p = map.keys[static_cast<std::size_t>(a)], &q = map.keys[static_cast<std::size_t>(b)];
                const bool first = has(p, true), second = has(q, true);
                return first != second ? first : CompareStringEx(LOCALE_NAME_USER_DEFAULT, 0, p.c_str(), -1, q.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
            });
        }

        // (while something is typed the game and other mods leave the keys alone)
        void Typing(bool a_on)
        {
            static bool on = false;
            if (on == a_on) return;
            on = a_on;
            if (const auto controls = RE::ControlMap::GetSingleton()) controls->AllowTextInput(a_on);
        }

        void OpenFind()
        {
            map.find.open = true, map.find.text.clear();
            input.typed.clear(), input.up = 0, input.pan = {}, input.back = false;
            Search();
            Typing(true);
            RE::PlaySound("UIMenuFocus");
        }

        void CloseFind()
        {
            map.find.open = false, input.back = false;
            Typing(false);
        }

        // The game's cursor is a menu of its own, made anew with ours: at first its picture stands in the middle of the screen, where its
        // file has it, and may be sent there once more before it is where the mouse is. Not seen till its place has settled; then it comes softly.
        struct
        {
            const RE::IMenu*  of = nullptr;
            Clock::time_point from, moved;
            double            x = 0.0, y = 0.0;
            float             in = 1.0f;       // how much of it is there
            bool              was = true;      // the game shows it at all (not with a gamepad)
            std::string       told;            // where it went, for the log
        } pointer;

        void PointerIs(RE::GFxMovieView& a_movie, float a_in)
        {
            pointer.in = a_in;
            a_movie.SetVariable("_root.mc_Cursor._alpha", RE::GFxValue(static_cast<double>(a_in) * 100.0));
            a_movie.SetVisible(pointer.was && a_in > 0.0f);  // (another mod's cursor may be called otherwise)
        }

        void WatchPointer()
        {
            const auto ui = RE::UI::GetSingleton();
            const auto menu = ui ? ui->GetMenu(RE::CursorMenu::MENU_NAME) : nullptr;
            if (!menu || !menu->uiMovie) return pointer = {}, void();
            auto&        movie = *menu->uiMovie;
            const auto   now = Clock::now();
            const auto   since = [&](Clock::time_point a_from) { return std::chrono::duration<float>(now - a_from).count(); };
            RE::GFxValue vx, vy;
            const bool   named = movie.GetVariable(&vx, "_root.mc_Cursor._x") && movie.GetVariable(&vy, "_root.mc_Cursor._y") && vx.IsNumber() && vy.IsNumber();
            const double x = named ? vx.GetNumber() : 0.0, y = named ? vy.GetNumber() : 0.0;
            if (pointer.of != menu.get()) {
                pointer = {};
                pointer.of = menu.get(), pointer.from = pointer.moved = now, pointer.x = x, pointer.y = y, pointer.was = movie.GetVisible();
                PointerIs(movie, 0.0f);
            }
            if (pointer.in >= 1.0f) return;
            if (const auto cursor = RE::MenuCursor::GetSingleton(); cursor && pointer.told.size() < 700) {
                const auto& c = cursor->GetRuntimeData();
                pointer.told += std::format(" {:.0f}ms:{:.0f},{:.0f}/{:.0f},{:.0f}", since(pointer.from) * 1000.0f, c.cursorPosX, c.cursorPosY, x, y);
            }
            // a leap, not the hand's movement: from there anew
            if (std::hypot(x - pointer.x, y - pointer.y) > 25.0) pointer.moved = now;
            pointer.x = x, pointer.y = y;
            const bool middle = named && std::hypot(x - 320.0, y - 240.0) < 2.0;
            if (pointer.in <= 0.0f && since(pointer.from) < 0.6f && (since(pointer.from) < 0.12f || since(pointer.moved) < 0.07f || (middle && since(pointer.from) < 0.3f))) return;
            static Clock::time_point last{};
            const float dt = pointer.in <= 0.0f ? 0.016f : std::clamp(since(last), 0.0f, 0.05f);
            last = now;
            PointerIs(movie, std::min(pointer.in + dt / 0.22f, 1.0f));
            if (pointer.in >= 1.0f) {
                logger::info("cursor: {}{}", named ? "place/picture" : "another mod's", pointer.told);
                pointer.told.clear();
            }
        }

        void PointerBack()  // as the other menus know it
        {
            const auto ui = RE::UI::GetSingleton();
            const auto menu = ui ? ui->GetMenu(RE::CursorMenu::MENU_NAME) : nullptr;
            if (menu && menu->uiMovie && pointer.of == menu.get() && pointer.in < 1.0f) PointerIs(*menu->uiMovie, 1.0f);
            pointer = {};
        }

        void Update()  // main thread, every frame of the menu
        {
            WatchPointer();
            const auto player = RE::PlayerCharacter::GetSingleton();
            const auto [w, h] = Screen();
            if (!player || w <= 0.0f || h <= 0.0f) return;
            if (!map.open) {
                Open(player, w, h);
                if (!map.open) return CloseNow();
            }
            const auto& s = Settings::Get();
            const float k = h / 1080.0f;
            const auto  now = Clock::now();
            const float dt = std::clamp(std::chrono::duration<float>(now - map.last).count(), 0.0f, 0.1f);
            map.last = now;
            // it comes and goes over the world's last picture: what lies under it is never drawn meanwhile (StillMenu)
            map.shown = std::clamp(map.shown + dt / 0.28f, 0.0f, 1.0f);
            if (map.closing && !std::exchange(map.gone, true)) {  // (it fades afterwards: ByeMenu)
                if (const auto to = std::exchange(map.travel, {}).get()) Travel(to.get());
                CloseNow();
                if (map.gameMap) {
                    passOnce = true;
                    if (const auto queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(RE::MapMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kShow, nullptr);
                }
            }
            if (map.closing) {  // no more of the keys
                const bool pad = input.pad;
                input = {};
                input.pad = pad;
            }
            if (LocalOver()) {  // the minimap mod's local map over ours: it has the keys
                const bool pad = input.pad;
                input = {};
                input.pad = pad;
                std::tie(map.lastX, map.lastY) = Cursor(w, h);
                map.under = true;
                return;
            }
            if (std::exchange(map.under, false) && map.picture) GatherAims(player);  // a mark may have been put there
            if (map.going.to && !map.closing && (map.going.gone += dt) > kGoes && map.lands.in <= 0.0f) Leave(player);  // (it is being read since GoTo)
            Toward(map.lands.in, map.lands.open ? 1.0f : 0.0f, dt, 0.045f);  // whether there is a world or not
            const bool there = Making::There();
            if (!there) {
                if (!Making::Has()) return CloseNow();
                Making::Bring();
            } else if (!map.picture) {
                Settle(player);
            }
            map.waited = map.picture ? 0.0f : map.waited + dt;
            const auto [cx, cy] = Cursor(w, h);
            const bool pad = input.pad;
            const float px = pad ? w * 0.5f : cx, py = pad ? h * 0.5f : cy;  // what points
            map.now.width = map.goal.width = w, map.now.height = map.goal.height = h;
            int hover = -1, hoverAim = -1, hoverNote = -1, lit = -1;
            int kindLit = -1;
            bool findLit = false, titleLit = false;
            if (map.going.to) {  // no more of the keys till it is there
                input = {};
                input.pad = pad;
            }
            if (map.picture) {
                map.since += dt;
                std::erase_if(map.aims, [](const Aim& a) { return a.going && a.in <= 0.0f; });
                auto&       v = map.now;
                const auto  before = v;
                const auto  stick = [](float a) { return std::abs(a) > 0.15f ? (a - std::copysign(0.15f, a)) / 0.85f : 0.0f; };
                // the mouse's movement in cursor pixels: learned while the cursor follows it freely
                const float cdx = cx - map.lastX, cdy = cy - map.lastY;
                const bool  free = !input.left && !input.right && cx > 2.0f && cx < w - 2.0f && cy > 2.0f && cy < h - 2.0f;
                const auto  learn = [&](float& a_gain, float a_cursor, float a_raw) { if (free && std::abs(a_raw) >= 2.0f && std::abs(a_cursor) >= 1.0f) a_gain = a_gain * 0.8f + std::clamp(a_cursor / a_raw, -10.0f, 10.0f) * 0.2f; };
                learn(map.gainX, cdx, input.rawX), learn(map.gainY, cdy, input.rawY);
                const auto fly = [&](float x, float y) { map.homing = true, map.homeX = x, map.homeY = y, map.homeVx = map.homeVy = map.panX = map.panY = 0.0f; };
                if (std::exchange(input.reset, false)) map.upright = true, map.spinYaw = map.spinTilt = map.yawV = map.tiltV = 0.0f;
                if (std::exchange(input.self, false)) { if (map.home.there) fly(map.home.at.x, map.home.at.y); else if (Choosing() && map.stands) GoTo(map.stands, std::nullopt); }
                const bool question = map.ask.what != Ask::What::kNone, asking = question || map.pick.open || map.lands.open;

                // ---- the list of worlds, and the title that opens it
                const bool canChoose = Choosing() && map.lands.all.size() > 1;
                titleLit = canChoose && !pad && !question && !map.pick.open && !map.find.open && TitleAt(map.title, w, k).Has(cx, cy);
                const auto landBox = LandsAt(static_cast<int>(map.lands.all.size()), w, h, k);
                const auto openLands = [&](bool a_on) {
                    map.lands.open = a_on, input.up = input.side = 0;
                    if (const auto it = std::ranges::find(map.lands.all, Making::OnlyOne()); a_on) map.lands.at = it == map.lands.all.end() ? 0 : static_cast<int>(it - map.lands.all.begin());
                    RE::PlaySound(a_on ? "UIMenuFocus" : "UIMenuCancel");
                };
                if (std::exchange(input.lands, false) && canChoose && !question && !map.pick.open) {
                    if (map.find.open) CloseFind();
                    openLands(!map.lands.open);
                } else if (map.lands.open) {
                    const int last = static_cast<int>(map.lands.all.size()) - 1;
                    map.lands.at = std::clamp(map.lands.at - std::exchange(input.up, 0) + std::exchange(input.side, 0) * landBox.down, 0, last);
                    const int under = pad ? -1 : landBox.Under(cx, cy);
                    if (under >= 0 && (cdx != 0.0f || cdy != 0.0f)) map.lands.at = under;
                    const bool up = std::exchange(input.released, false) && map.dragged < 5.0f * k;
                    if (std::exchange(input.yes, false) || (up && under >= 0)) {
                        const auto to = map.lands.all[static_cast<std::size_t>(up ? under : map.lands.at)];
                        map.lands.open = false;
                        RE::PlaySound("UIMenuOK");
                        GoTo(to, std::nullopt);
                    } else if (std::exchange(input.no, false) || (up && !landBox.area.Has(cx, cy))) {
                        openLands(false);
                    }
                    input.wheel = 0;
                } else if (titleLit && input.released && map.dragged < 5.0f * k && map.onUi) {
                    input.released = false;
                    openLands(true);
                }

                // ---- the box of marks
                if (map.pick.open) {
                    float x, y;
                    v.ToScreen(map.pick.at.x, map.pick.at.y, map.pick.at.z, x, y);
                    const auto box = PickAt(x, y, w, h, k);
                    auto&      at = map.pick.lit;
                    const int  under = pad ? -1 : box.Under(cx, cy), by = std::exchange(input.side, 0), down = -std::exchange(input.up, 0);
                    if (!pad) at = under;
                    else {
                        at = std::clamp(at + by, 0, static_cast<int>(Picks().size()) - 1);
                        constexpr int first = Notes::kColours + 1;
                        if (down > 0) at = at < first ? first + at : std::min(at + PickBox::kAcross, static_cast<int>(Picks().size()) - 1);
                        else if (down < 0) at = at < first ? at : at < first + PickBox::kAcross ? std::min(at - first, first - 1) : at - PickBox::kAcross;
                    }
                    const bool up = std::exchange(input.released, false) && map.dragged < 5.0f * k;
                    if (at >= 0 && ((up && under >= 0) || (std::exchange(input.yes, false) && pad))) Put(player, at);
                    else if (std::exchange(input.no, false) || (up && !box.area.Has(cx, cy))) map.pick.open = false, RE::PlaySound("UIMenuCancel");
                    input.wheel = 0, input.yes = false;
                    if (!map.pick.open) at = std::max(at, 0);
                }
                Toward(map.pick.in, map.pick.open ? 1.0f : 0.0f, dt, 0.05f);

                // ---- the search and the strip of kinds: they take the mouse and the keys before the map does
                auto&      find = map.find;
                const auto strip = StripAt(static_cast<int>(map.kinds.size()), w, h, k);
                const int  rows = find.open ? std::min(kRows, static_cast<int>(find.hits.size())) : 0;
                const bool onStrip = !pad && s.legend && !asking && strip.area.Has(cx, cy), onFind = !pad && !asking && FindAt(w, k).Has(cx, cy);
                const bool onList = !pad && !asking && find.open && Area{ RowAt(0, w, k).x0, FindAt(w, k).y1, RowAt(0, w, k).x1, RowAt(std::max(rows, 1), w, k).y0 + 10.0f * k }.Has(cx, cy);
                const bool onUi = onStrip || onFind || onList || titleLit;
                findLit = onFind;
                if (onStrip) kindLit = strip.Under(cx, cy);
                if (input.pressed) map.onUi = onUi, map.dragged = 0.0f;
                const bool alone = std::exchange(input.rightPressed, false) && onUi;
                if (alone) map.turnOff = true;
                if (!input.right) map.turnOff = false;
                if (std::exchange(input.find, false) && !asking) find.open ? CloseFind() : OpenFind();
                if (find.open) {
                    if (const auto typed = std::exchange(input.typed, {}); !typed.empty() && find.text.size() < 40) find.text += typed, Search();
                    if (input.back) {
                        if (find.back <= 0.0f && !find.text.empty()) find.text.pop_back(), Search();
                        find.back = find.back == 0.0f ? 0.4f : find.back <= 0.0f ? 0.045f : find.back;
                        find.back -= dt;
                        if (find.back == 0.0f) find.back = -0.001f;
                    } else {
                        find.back = 0.0f;
                    }
                    const int last = static_cast<int>(find.hits.size()) - 1;
                    if (const int by = std::exchange(input.up, 0)) {
                        find.at = std::clamp(find.at - by, 0, std::max(last, 0));
                        find.first = std::clamp(find.first, find.at - kRows + 1, find.at);
                    }
                    if (onList) find.first -= std::exchange(input.wheel, 0) * 3;
                    find.first = std::clamp(find.first, 0, std::max(last + 1 - kRows, 0));
                    if (onList && (cdx != 0.0f || cdy != 0.0f)) for (int i = 0; i < rows; ++i) if (RowAt(i, w, k).Has(cx, cy)) find.at = find.first + i;
                    const auto choose = [&](int a_hit) {
                        if (a_hit < 0 || a_hit > last) return;
                        map.found = find.hits[static_cast<std::size_t>(a_hit)];
                        const auto& mark = map.marks[static_cast<std::size_t>(map.found)];
                        const auto& to = mark.at;
                        if (Away(mark)) GoTo(mark.world, to);
                        else fly(to.x, to.y), map.goal.range = std::min(map.goal.range, 26000.0f);
                        CloseFind();
                        RE::PlaySound("UIMenuOK");
                    };
                    const bool up = input.released && map.dragged < 5.0f * k;
                    if (std::exchange(input.yes, false)) choose(find.at);
                    else if (up && map.onUi && onList) { for (int i = 0; i < rows; ++i) if (RowAt(i, w, k).Has(cx, cy)) { choose(find.first + i); break; } input.released = false; }
                    else if (std::exchange(input.no, false) || (up && !onStrip && !onFind)) CloseFind(), input.released = false;
                } else {
                    input.typed.clear(), input.up = 0;
                    if (input.released && map.dragged < 5.0f * k && map.onUi && onFind) OpenFind(), input.released = false;
                }
                Toward(find.in, find.open ? 1.0f : 0.0f, dt, 0.06f);
                if (s.legend && !map.kinds.empty()) {
                    const int  n = static_cast<int>(map.kinds.size());
                    const int  by = std::exchange(input.side, 0);
                    if (by) map.kindAt = map.kindAt < 0 ? (by > 0 ? 0 : n) : (map.kindAt + by + n + 1) % (n + 1);
                    if (!pad) map.kindAt = -1;
                    else if (!asking && !find.open) kindLit = map.kindAt;
                    const bool click = (input.released && map.dragged < 5.0f * k && map.onUi && onStrip) || (std::exchange(input.toggle, false) && pad && kindLit >= 0);
                    if (auto& to = Settings::Get(); kindLit >= 0 && (click || (alone && onStrip))) {
                        const int  one = kindLit > 0 ? map.kinds[static_cast<std::size_t>(kindLit - 1)].kind : -1;
                        const auto rest = [&](bool a_off) { return std::ranges::all_of(map.kinds, [&](const auto& e) { return e.kind == one || to.Off(e.kind) == a_off; }); };
                        const auto all = [&](bool a_off) { for (const auto& e : map.kinds) to.SetOff(e.kind, a_off); };
                        if (one < 0) all(rest(false));  // (some are off: all on)
                        else if (alone && rest(true) && !to.Off(one)) all(false);  // only this; again: all
                        else if (alone) all(true), to.SetOff(one, false);
                        else to.SetOff(one, !to.Off(one));
                        map.dirty = true, map.found = -1;
                        RE::PlaySound("UIMenuFocus");
                    }
                }
                input.toggle = false, input.side = 0;
                if (onUi || map.onUi) input.released = false;

                // ---- turning: the right button held, the right stick; let go in a flick, it spins on
                const bool  byMouse = input.right && !pad && !map.turnOff, byStick = stick(input.rightStick.first) != 0.0f || stick(input.rightStick.second) != 0.0f;
                const float speed = s.turnSpeed;
                if (byMouse || byStick) {
                    const float yaw = ((byMouse ? input.rawX * 0.0028f : 0.0f) + stick(input.rightStick.first) * 1.5f * dt) * speed * (s.invertX ? -1.0f : 1.0f);
                    const float tilt = ((byMouse ? -input.rawY * 0.0022f : 0.0f) + stick(input.rightStick.second) * dt) * speed * (s.invertY ? -1.0f : 1.0f);
                    if (dt > 0.0f) {
                        const float e = 1.0f - std::exp(-dt / 0.05f);
                        map.spinYaw += (yaw / dt - map.spinYaw) * e, map.spinTilt += (tilt / dt - map.spinTilt) * e;
                    }
                    map.upright = false;
                    if (yaw != 0.0f || tilt != 0.0f) Ground(v);
                    v.yaw += yaw, v.tilt = std::clamp(v.tilt + tilt, 20.0f * kDeg, 90.0f * kDeg);
                } else if (std::hypot(map.spinYaw, map.spinTilt) > 0.04f) {
                    v.yaw += map.spinYaw * dt, v.tilt = std::clamp(v.tilt + map.spinTilt * dt, 20.0f * kDeg, 90.0f * kDeg);
                    const float slow = std::exp(-4.0f * dt);
                    map.spinYaw *= slow, map.spinTilt *= slow;
                } else {
                    map.spinYaw = map.spinTilt = 0.0f;
                }
                if (map.upright) {
                    constexpr float aim = 60.0f * kDeg;
                    Ground(v);
                    v.yaw = Glide(std::remainder(v.yaw, 2.0f * std::numbers::pi_v<float>), 0.0f, map.yawV, 0.28f, dt), v.tilt = Glide(v.tilt, aim, map.tiltV, 0.28f, dt);
                    if (std::abs(v.yaw) < 0.002f && std::abs(v.tilt - aim) < 0.002f) v.yaw = 0.0f, v.tilt = aim, map.upright = false;
                }

                // ---- zooming towards what points; the view runs after its goal, never past the picture there is
                float in = static_cast<float>(std::exchange(input.wheel, 0)) + ((input.in ? 1.0f : 0.0f) - (input.out ? 1.0f : 0.0f)) * 7.0f * dt;
                if (in != 0.0f) map.goal.range = std::clamp(map.goal.range * std::pow(0.82f, in), 1500.0f, MostRange(w, h)), map.homing = false;
                if (std::abs(map.goal.range / v.range - 1.0f) > 1.0e-4f) {
                    // its pace changes smoothly; flying somewhere: about the middle
                    const float ax = map.homing ? w * 0.5f : px, ay = map.homing ? h * 0.5f : py;
                    float       to = std::exp(Glide(std::log(v.range), std::log(map.goal.range), map.zoomV, 0.2f, dt));
                    if (std::abs(map.goal.range / to - 1.0f) < 0.0015f) to = map.goal.range, map.zoomV = 0.0f;
                    const auto step = [&] {
                        auto next = v;
                        next.range = to;
                        float x0, y0, x1, y1;
                        v.ToGround(ax, ay, x0, y0), next.ToGround(ax, ay, x1, y1);
                        next.x += x0 - x1, next.y += y0 - y1;
                        return next;
                    };
                    v = step();
                } else {
                    map.zoomV = 0.0f;
                }

                // ---- moving: dragged, by the keys, by the left stick
                float dx = 0.0f, dy = 0.0f;
                if (std::exchange(input.pressed, false)) map.dragged = 0.0f;
                if (input.left && !asking) {
                    dx = input.rawX * map.gainX, dy = input.rawY * map.gainY;
                    map.dragged += std::hypot(dx, dy);
                    if (map.dragged < 5.0f * k || map.onUi) dx = dy = 0.0f;
                }
                const float step = h * 0.9f * dt;
                Toward(map.panX, (input.pan[1] ? 1.0f : 0.0f) - (input.pan[3] ? 1.0f : 0.0f) - stick(input.leftStick.first) * 1.3f, dt, 0.07f);
                Toward(map.panY, (input.pan[0] ? 1.0f : 0.0f) - (input.pan[2] ? 1.0f : 0.0f) + stick(input.leftStick.second) * 1.3f, dt, 0.07f);
                dx += map.panX * step, dy += map.panY * step;
                if (dx != 0.0f || dy != 0.0f) {
                    const float across = -dx / v.Scale(), along = dy / v.Scale() / std::sin(v.tilt), sy = std::sin(v.yaw), cy2 = std::cos(v.yaw);
                    v.x += cy2 * across + sy * along, v.y += -sy * across + cy2 * along;
                    map.homing = false;
                }
                if (map.homing) {
                    v.x = Glide(v.x, map.homeX, map.homeVx, 0.42f, dt), v.y = Glide(v.y, map.homeY, map.homeVy, 0.42f, dt);
                    if (std::hypot(map.homeX - v.x, map.homeY - v.y) < v.range * 0.001f) map.homing = false;
                }
                float box[4]{};
                if (Render::Box(box)) v.x = std::clamp(v.x, box[0], box[2]), v.y = std::clamp(v.y, box[1], box[3]);
                {
                    const float e = 1.0f - std::exp(-dt / 0.06f), vx = dt > 0.0f && before.z == v.z ? (v.x - before.x) / dt : 0.0f, vy = dt > 0.0f && before.z == v.z ? (v.y - before.y) / dt : 0.0f;
                    map.vx += (vx - map.vx) * e, map.vy += (vy - map.vy) * e;
                    if (std::hypot(map.vx, map.vy) * v.Scale() < 4.0f) map.vx = map.vy = 0.0f;
                }
                {
                    const bool alters = v.range != before.range || v.yaw != before.yaw || v.tilt != before.tilt;
                    Toward(map.rest, alters ? 0.0f : 1.0f, dt, 0.03f);  // (till then each picture is drawn whole)
                    if (!alters && (dx != 0.0f || dy != 0.0f)) map.rest = 1.0f;
                }
                // where it is on its way to
                const float range = map.goal.range;
                map.goal = v;
                map.goal.range = range;
                map.goal.yaw += map.spinYaw * 0.04f, map.goal.tilt = std::clamp(map.goal.tilt + map.spinTilt * 0.04f, 20.0f * kDeg, 90.0f * kDeg);
                if (range != v.range) {  // zoomed towards a point: the middle moves too
                    float x0, y0, x1, y1;
                    const float ax = map.homing ? w * 0.5f : px, ay = map.homing ? h * 0.5f : py;
                    v.ToGround(ax, ay, x0, y0), map.goal.ToGround(ax, ay, x1, y1);
                    map.goal.x += x0 - x1, map.goal.y += y0 - y1;
                }

                // ---- what is pointed at
                if (question && map.ask.what != Ask::What::kNone) {
                    const auto b = BoxOf(map.ask, w, h, k);
                    for (int i = 0; i < b.buttons; ++i) if (!pad && cx >= b.bx[i][0] && cx <= b.bx[i][1] && cy >= b.by0 && cy <= b.by1) lit = i;
                } else if (!asking && !map.pick.open && !map.lands.open && !map.going.to && !onUi && !map.closing && !input.right && !(input.left && map.dragged >= 5.0f * k)) {
                    float nearest = IconHalf(v, k) * 1.25f;
                    const auto look = [&](const RE::NiPoint3& a_at) { float x, y; v.ToScreen(a_at.x, a_at.y, a_at.z, x, y); return std::hypot(x - px, y - py); };
                    for (int i = 0; i < static_cast<int>(map.aims.size()); ++i) if (const auto& a = map.aims[static_cast<std::size_t>(i)]; a.going || a.in < 0.5f) continue; else if (const float d = look(a.at); d < nearest * 0.7f) nearest = d, hoverAim = i;
                    for (int i = 0; i < static_cast<int>(map.marks.size()); ++i) {
                        const auto& m = map.marks[static_cast<std::size_t>(i)];
                        if (m.in < 0.5f) continue;
                        if (const float d = look(m.at); d <= nearest) nearest = d, hover = i, hoverAim = -1;
                    }
                    // the player's own stand over all
                    const float half = IconHalf(v, k);
                    for (int i = 0; i < static_cast<int>(map.notes.size()); ++i) {
                        const auto& n = map.notes[static_cast<std::size_t>(i)];
                        float       x, y;
                        v.ToScreen(n.at.x, n.at.y, n.at.z, x, y);
                        if (const auto head = PinHead(x, y, half); !n.going && n.in >= 0.5f && std::hypot(head.x - px, head.y - py) <= half * 1.25f) hoverNote = i, hover = hoverAim = -1;
                    }
                }
                if (std::exchange(input.strike, false) && hover >= 0) {  // a line through it, or off it again
                    auto&      m = map.marks[static_cast<std::size_t>(hover)];
                    const bool on = !m.Struck();
                    m.own = -1;
                    if (m.Struck() != on) m.own = on;  // (as it would be by itself: no word of the player's is needed)
                    Notes::Cross(m.id, m.own < 0 ? std::nullopt : std::optional(on));
                    RE::PlaySound(on ? "UIMenuOK" : "UIMenuCancel");
                }
                const bool click = std::exchange(input.released, false) && map.dragged < 5.0f * k, yes = std::exchange(input.yes, false), no = std::exchange(input.no, false);
                if (question) {
                    const bool only = map.ask.what == Ask::What::kTell;
                    if (yes || (click && lit == 0)) Answer(player, !only);
                    else if (no || (click && lit == 1)) Answer(player, false);
                } else if (map.pick.open || map.lands.open || map.going.to) {
                } else if (no) {
                    Close();
                } else if ((click || yes) && !asking) {
                    map.found = -1;
                    Press(player, hover, hoverAim, hoverNote, px, py);
                }
                // ---- each mark comes and goes: from the screen's middle outwards once the map is there
                const bool anew = map.scene > 0;  // another world was chosen; else the map has just been opened: all at once, as fast as it closes
                const auto most = [&](float a_after) { return !anew && !map.going.to ? map.since < 0.4f ? Soft(map.since / 0.2f) : 1.0f : map.going.to ? Soft(1.0f - map.going.gone / (kGoes * 0.95f)) : map.since < 3.0f ? Soft((map.since - a_after) / kComes) : 1.0f; };  // never more of one than this
                const auto come = [&](float& a_in, bool a_want, float a_after, float a_time) { if (map.going.to) a_in = std::min(a_in, most(0.0f)); else if (!anew && map.since < 0.4f) a_in = a_want ? most(0.0f) : 0.0f; else Toward(a_in, a_want ? 1.0f : 0.0f, dt, a_time), a_in = std::min(a_in, most(a_after)); };
                for (int i = 0; i < static_cast<int>(map.marks.size()); ++i) {
                    auto&      m = map.marks[static_cast<std::size_t>(i)];
                    const bool want = !map.going.to && !Away(m) && (i == map.found || ((m.known || s.heard) && !s.Off(m.kind)));
                    float      after = 0.0f;
                    if (anew && map.since < 3.0f) { float x, y; v.ToScreen(m.at.x, m.at.y, m.at.z, x, y); after = 0.15f + 0.6f * std::min(std::hypot(x - w * 0.5f, y - h * 0.5f) / w, 1.0f); }
                    come(m.in, want, after, 0.09f);
                    Toward(m.hot, i == hover ? 1.0f : 0.0f, dt, 0.05f), Toward(m.struck, m.Struck() ? 1.0f : 0.0f, dt, 0.06f);
                }
                for (auto& a : map.aims) come(a.in, !a.going && (a.own || !s.Off(Kinds::kQuests)), 0.35f, a.going ? 0.13f : 0.09f);
                std::erase_if(map.notes, [](const Note& n) { return n.going && n.in <= 0.0f; });
                if (hoverNote >= static_cast<int>(map.notes.size())) hoverNote = -1;
                for (int i = 0; i < static_cast<int>(map.notes.size()); ++i) {
                    auto& n = map.notes[static_cast<std::size_t>(i)];
                    come(n.in, !n.going, 0.3f, 0.07f), Toward(n.hot, i == hoverNote ? 1.0f : 0.0f, dt, 0.05f);
                }
            } else {
                input.pressed = input.released = input.yes = input.find = input.toggle = input.lands = input.strike = false;
                input.typed.clear(), input.up = input.side = input.wheel = 0;
                if (std::exchange(input.no, false)) Close();
            }
            input.rawX = input.rawY = 0.0f;
            map.lastX = cx, map.lastY = cy;

            auto next = std::make_shared<Frame>();
            next->has = true, next->ready = map.picture && there, next->pad = pad;
            // moved, the picture and all on it go by whole pixels; zoomed or turned, freely, and settle softly afterwards
            next->now = map.now, next->rest = map.rest;
            Render::Snap(next->now);
            next->now.x = std::lerp(map.now.x, next->now.x, map.rest), next->now.y = std::lerp(map.now.y, next->now.y, map.rest);
            next->goal = map.goal, next->vx = map.vx, next->vy = map.vy;
            TakeLook(next->look), TakeWeather(next->weather, next->look.night);
            next->marks = map.marks, next->aims = map.aims, next->home = map.home;
            next->notes = map.notes, next->hoverNote = hoverNote;
            next->scene = map.scene, next->waited = map.waited;
            next->there = map.going.to ? Soft(1.0f - map.going.gone / (kGoes * 0.95f)) : map.scene ? Soft((map.since - 0.2f) / kComes) : 1.0f;
            next->pick.in = map.pick.in, next->pick.lit = map.pick.lit, next->pick.at = map.pick.at;
            if (Choosing() && map.lands.all.size() > 1) {
                next->lands.can = true, next->lands.lit = titleLit, next->lands.in = map.lands.in, next->lands.at = map.lands.at;
                for (const auto world : map.lands.all) next->lands.rows.push_back({ Making::Name(*world), world == map.stands, Making::Shows(*world), map.lands.quests.contains(world) });
            }
            next->hover = hover, next->hoverAim = hoverAim, next->ask = map.ask, next->askLit = lit;
            // the world in the middle of the screen, and what the others are called
            if (!Making::OnlyOne()) for (const auto& lying : Making::Worlds()) {
                if (lying.alone) continue;
                const auto name = Making::Name(lying);
                const auto& p = *lying.piece;
                if (name && *name) next->worlds.push_back({ name, static_cast<float>(p.x0 + p.x1 + 1 + 2 * p.dx) * 2048.0f, (static_cast<float>(p.y0 + p.dy) + p.fade * 0.8f) * 4096.0f, lying.minor ? 1 : 0 });
            }
            if (auto at = RE::NiPoint3{ map.now.x, map.now.y, 0.0f }; const auto on = Making::FromMap(at)) map.title = Making::Name(*on);
            next->title = map.title;
            next->visit = map.visit, next->dt = dt, next->ui = map.ui, next->shown = map.shown * map.shown * (3.0f - 2.0f * map.shown), next->found = map.found;
            if (s.legend) {
                next->kinds = map.kinds, next->kindLit = kindLit;
                for (auto& each : next->kinds) each.on = !s.Off(each.kind);
            }
            {
                auto& to = next->find;
                to.open = map.find.open, to.lit = findLit, to.in = map.find.in, to.text = Narrow(map.find.text);
                to.first = map.find.first, to.total = static_cast<int>(map.find.hits.size()), to.at = map.find.at;
                for (int i = to.first; i < std::min(to.first + kRows, to.total); ++i) {
                    const auto& m = map.marks[static_cast<std::size_t>(map.find.hits[static_cast<std::size_t>(i)])];
                    const auto  world = m.world && (Choosing() ? m.world != Making::OnlyOne() : !Making::OnlyOne() && m.world != &Making::Worlds().front()) ? Making::Name(*m.world) : nullptr;
                    to.rows.push_back({ m.name, world ? world : "", m.type, m.known });
                }
            }
            next->opened = std::chrono::duration<float>(now - map.openedAt).count();
            std::scoped_lock guard(frameLock);
            frame = std::move(next);
        }

        void Closed(bool a_softly)
        {
            if (map.open && a_softly) {
                std::scoped_lock guard(frameLock);
                bye = frame && frame->has && frame->ready ? std::make_shared<Frame>(*frame) : nullptr;
                if (const auto queue = RE::UIMessageQueue::GetSingleton(); queue && bye) queue->AddMessage(kBye, RE::UI_MESSAGE_TYPE::kShow, nullptr);
            }
            PointerBack();
            Still(false);
            ready = false;
            if (!map.open) return;
            auto& s = Settings::Get();
            const bool other = map.scene > 0;
            if (map.picture && s.remember && (map.home.there || (!other && !Keeps())) && (std::abs(s.range - map.goal.range) > 1.0f || std::abs(s.tilt - map.now.tilt / kDeg) > 0.1f)) {
                s.range = map.goal.range, s.tilt = map.now.tilt / kDeg;
                Settings::Save();
            }
            else if (map.dirty) Settings::Save();
            Typing(false);
            logger::info("map: closed, {:.0f} x {:.0f}; {}", map.now.width, map.now.height, Render::Spent());
            Render::Recount();
            Making::Ahead(nullptr);
            if (map.picture) leftAt = { true, Shown(), standsOn ? standsOn->piece : nullptr, map.now };
            map = {};
            if (other) LandsChanged();  // the character's own again
            RestLater();
            focusQuest = false;
            if (!s.keepLoaded) Render::Unload();
            std::scoped_lock guard(frameLock);
            frame.reset();
        }

        // ---- the icons: the game's own, drawn once
        std::mutex                      iconLock;
        std::unique_ptr<Markers::Sheet> iconSheet;                 // drawn, not on the GPU yet
        std::array<std::array<Markers::Icon, 2>, Markers::kTypes> icons;  // render thread
        ID3D11ShaderResourceView*       iconView = nullptr;

        void DrawIcons()
        {
            // the one the game's menu uses: a UI mod's loose file, else the game's own archive
            const auto       root = std::filesystem::path("Data");
            auto             sheet = std::make_unique<Markers::Sheet>();
            GameFiles::Bytes file;
            // other mods' own
            std::map<std::string, GameFiles::Bytes> theirs;
            std::vector<Markers::Extra>             extra;
            for (const auto& icon : others) {
                const auto path = icon.from.path.empty() ? std::string("Resources\\comapresources.swf") : icon.from.path;
                const auto [at, fresh] = theirs.try_emplace(path);
                if (fresh) {
                    if (std::ifstream in(root / "MapMarkers" / path, std::ios::binary); in) at->second.assign(std::istreambuf_iterator<char>(in), {});
                    else logger::warn("icons: no MapMarkers/{}", path);
                }
                extra.push_back({ icon.type, &at->second, icon.from.known, icon.from.unknown, icon.from.scale });
            }
            GameFiles::Bytes skyui;
            if (std::ifstream in(root / "Interface/skyui/mapmarkerart.swf", std::ios::binary); in) skyui.assign(std::istreambuf_iterator<char>(in), {}), Markers::Skyui(skyui, extra);
            const auto       draws = [&] { return !file.empty() && Markers::Draw(file, extra, *sheet); };
            if (std::ifstream in(root / "Interface/map.swf", std::ios::binary); in) file.assign(std::istreambuf_iterator<char>(in), {});
            bool ok = draws();
            if (!ok) {
                const GameFiles::Meshes archive({ root / "Skyrim - Interface.bsa" }, {});
                ok = archive.Read("interface\\map.swf", file) && draws();
            }
            if (!ok) {
            logger::warn("icons: none in Interface/map.swf: plain ones are drawn");
            return;
        }
            std::scoped_lock guard(iconLock);
            iconSheet = std::move(sheet);
        }

        void IconsUp(ID3D11Device* d, ID3D11DeviceContext* c)
        {
            std::unique_ptr<Markers::Sheet> sheet;
            {
                std::scoped_lock guard(iconLock);
                sheet = std::move(iconSheet);
            }
            if (!sheet) return;
            const D3D11_TEXTURE2D_DESC t{ static_cast<UINT>(sheet->width), static_cast<UINT>(sheet->height), 4, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS };
            // under nothing the colour of what is next to it, or the smaller ones get dark edges
            ID3D11Texture2D* texture = nullptr;
            if (FAILED(d->CreateTexture2D(&t, nullptr, &texture))) return;
            if (SUCCEEDED(d->CreateShaderResourceView(texture, nullptr, &iconView))) {
                c->UpdateSubresource(texture, 0, nullptr, sheet->pixels.data(), static_cast<UINT>(sheet->width) * 4, 0);
                c->GenerateMips(iconView);
                icons = sheet->icons;
            }
            texture->Release();
        }

        // ---- drawing
        void Write(Overlay::Sprites& c, float a_size, float a_x, float a_y, Color a_color, std::string_view a_text)
        {
            c.Text(a_size, { a_x, a_y }, a_color, a_text);
        }

        // a place's name: on a dark cloud of its own, wherever on the screen it moves
        void Cloud(Overlay::Sprites& c, float a_size, float a_x, float a_y, float a_wide, float a_by)
        {
            c.Halo({ a_x - a_size * 1.0f, a_y - a_size * 0.36f }, { a_x + a_wide + a_size * 1.0f, a_y + a_size * 1.62f }, Fade(Rgb(12, 11, 9, 205), a_by));
        }
        void Name(Overlay::Sprites& c, float a_size, float a_x, float a_y, Color a_color, std::string_view a_text)
        {
            c.floating = true;
            c.Text(a_size, { a_x, a_y }, a_color, a_text);
            c.floating = false;
        }

        // a_wide: so many px more all round (what is behind it: its dark edge)
        void Arrow(Overlay::Sprites& c, V2 a_at, float a_size, float a_angle, Color a_color, float a_wide = 0.0f)
        {
            const float s = std::sin(a_angle), o = std::cos(a_angle), e = a_wide / a_size;
            const auto  p = [&](float x, float y) { return V2{ a_at.x + (x * o - y * s) * a_size, a_at.y + (x * s + y * o) * a_size }; };
            const V2    at[]{ p(0.0f, -1.0f - 2.4f * e), p(0.72f + 1.5f * e, 0.85f + 1.25f * e), p(0.0f, 0.42f + 1.15f * e), p(-0.72f - 1.5f * e, 0.85f + 1.25f * e) };
            c.Shape(at, at[2], a_color);
        }

        void Diamond(Overlay::Sprites& c, V2 a_at, float a_r, Color a_color)
        {
            const V2 at[]{ { a_at.x, a_at.y - a_r * 1.35f }, { a_at.x + a_r, a_at.y }, { a_at.x, a_at.y + a_r * 1.35f }, { a_at.x - a_r, a_at.y } };
            c.Shape(at, a_at, a_color);
        }

        bool Icon(Canvas& c, int a_type, bool a_known, V2 a_at, float a_r, Color a_tint)
        {
            auto icon = icons[static_cast<std::size_t>(a_type)][a_known];
            if (icon.size <= 0.0f) icon = icons[static_cast<std::size_t>(a_type)][!a_known];
            if (icon.size <= 0.0f && a_type >= Markers::kGame) return Icon(c, Kinds::Of(a_type) < Kinds::kCount ? Kinds::kAll[Kinds::Of(a_type)].icon : 11, a_known, a_at, a_r, a_tint);  // (its file is not there)
            if (!iconView || icon.size <= 0.0f) return false;
            const float z = a_r * icon.size * static_cast<float>(Markers::kCell) / static_cast<float>(Markers::kCell - 6);
            c.RoundImage(iconView, { a_at.x - z, a_at.y - z }, { a_at.x + z, a_at.y + z }, a_tint, 0.0f, { icon.u0, icon.u1 - icon.u0, 0.0f, icon.v0, 0.0f, icon.v1 - icon.v0 });
            return true;
        }

        // a line through a marker, drawn from its lower left on; a_much: how much of it, a_in: how clearly
        void Strike(Overlay::Sprites& c, V2 a_at, float a_r, float a_much, float a_in)
        {
            const float d = a_r * 0.80f, x = a_at.x - d + 2.0f * d * a_much, y = a_at.y + d * 0.86f * (1.0f - 2.0f * a_much), wide = std::max(a_r * 0.20f, 2.0f);
            const V2    from{ a_at.x - d, a_at.y + d * 0.86f }, to{ x, y };
            c.Line(from, to, Rgb(12, 10, 9, static_cast<int>(225.0f * a_in)), wide * 2.0f), c.Line(from, to, Rgb(214, 74, 56, static_cast<int>(255.0f * a_in)), wide);
        }

        // the pins' colours: the plain ones, then those with a sign
        constexpr Color kPinColours[Notes::kColours]{ Rgb(214, 66, 54), Rgb(232, 134, 46), Rgb(238, 204, 76), Rgb(96, 182, 84), Rgb(78, 148, 226), Rgb(164, 104, 214),
            Rgb(186, 44, 40), Rgb(74, 66, 72), Rgb(176, 112, 40), Rgb(214, 98, 30), Rgb(58, 116, 188), Rgb(196, 146, 24), Rgb(56, 134, 74), Rgb(36, 128, 132), Rgb(98, 104, 116), Rgb(142, 104, 32), Rgb(84, 140, 40) };

        // a sign drawn in lines and areas, from the cross on; a_r: half of its square, a_back: what it is drawn on
        void Sign(Overlay::Sprites& c, int a_sign, V2 a_at, float a_r, Color a_ink, Color a_back)
        {
            const auto p = [&](float x, float y) { return V2{ a_at.x + x * a_r, a_at.y + y * a_r }; };
            const auto shape = [&](std::initializer_list<V2> a_of, V2 a_from) { std::vector<V2> at; for (const auto& o : a_of) at.push_back(p(o.x, o.y)); c.Shape(at, p(a_from.x, a_from.y), a_ink); };
            const auto box = [&](float x0, float y0, float x1, float y1, Color a_color, float a_round) { c.RoundFill(p(x0, y0), p(x1, y1), a_color, a_round * a_r); };
            switch (a_sign) {
            case 0:  // a cross
                c.Line(p(-0.62f, -0.62f), p(0.62f, 0.62f), a_ink, 0.36f * a_r), c.Line(p(-0.62f, 0.62f), p(0.62f, -0.62f), a_ink, 0.36f * a_r);
                break;
            case 1:  // a skull
                c.Disc(p(0.0f, -0.18f), 0.68f * a_r, a_ink), box(-0.38f, 0.2f, 0.38f, 0.8f, a_ink, 0.12f);
                c.Disc(p(-0.27f, -0.1f), 0.2f * a_r, a_back), c.Disc(p(0.27f, -0.1f), 0.2f * a_r, a_back);
                { const V2 nose[]{ p(0.0f, 0.12f), p(0.11f, 0.32f), p(-0.11f, 0.32f) }; c.Shape(nose, p(0.0f, 0.25f), a_back); }
                for (const float x : { -0.13f, 0.13f }) c.Line(p(x, 0.52f), p(x, 0.82f), a_back, 0.09f * a_r);
                break;
            case 2:  // a chest
                box(-0.76f, -0.58f, 0.76f, -0.06f, a_ink, 0.26f), box(-0.76f, -0.3f, 0.76f, -0.06f, a_ink, 0.02f), box(-0.76f, 0.06f, 0.76f, 0.62f, a_ink, 0.08f);
                c.Disc(p(0.0f, 0.02f), 0.26f * a_r, a_back), c.Disc(p(0.0f, 0.02f), 0.15f * a_r, a_ink);
                break;
            case 3:  // !
                shape({ { -0.2f, -0.8f }, { 0.2f, -0.8f }, { 0.11f, 0.26f }, { -0.11f, 0.26f } }, { 0.0f, -0.3f }), c.Disc(p(0.0f, 0.62f), 0.19f * a_r, a_ink);
                break;
            case 4: {  // ?
                V2 last{};
                for (int i = 0; i <= 14; ++i) {
                    const float a = (-180.0f + 235.0f * static_cast<float>(i) / 14.0f) * kDeg;
                    const V2    at = p(std::cos(a) * 0.38f, -0.38f + std::sin(a) * 0.38f);
                    if (i) c.Line(last, at, a_ink, 0.24f * a_r), c.Disc(at, 0.12f * a_r, a_ink);
                    last = at;
                }
                c.Line(last, p(0.0f, 0.12f), a_ink, 0.24f * a_r), c.Disc(p(0.0f, 0.12f), 0.12f * a_r, a_ink), c.Line(p(0.0f, 0.1f), p(0.0f, 0.3f), a_ink, 0.24f * a_r), c.Disc(p(0.0f, 0.64f), 0.17f * a_r, a_ink);
                break;
            }
            case 5: {  // a star
                V2 at[10];
                for (int i = 0; i < 10; ++i) { const float a = static_cast<float>(i) * 36.0f * kDeg, q = i % 2 ? 0.37f : 0.88f; at[i] = p(std::sin(a) * q, 0.06f - std::cos(a) * q); }
                c.Shape(at, p(0.0f, 0.06f), a_ink);
                break;
            }
            case 6:  // a flag
                c.Line(p(-0.44f, -0.8f), p(-0.44f, 0.82f), a_ink, 0.16f * a_r), shape({ { -0.42f, -0.78f }, { 0.7f, -0.36f }, { -0.42f, 0.08f } }, { -0.1f, -0.36f });
                break;
            case 7:  // a house
                shape({ { 0.0f, -0.78f }, { 0.84f, 0.02f }, { -0.84f, 0.02f } }, { 0.0f, -0.2f }), box(-0.56f, -0.02f, 0.56f, 0.68f, a_ink, 0.05f), box(-0.17f, 0.2f, 0.17f, 0.7f, a_back, 0.03f);
                break;
            case 8:  // a padlock
                c.Ring(p(0.0f, -0.26f), 0.36f * a_r, a_ink, 0.17f * a_r), box(-0.56f, -0.16f, 0.56f, 0.7f, a_ink, 0.12f), c.Disc(p(0.0f, 0.18f), 0.14f * a_r, a_back), c.Line(p(0.0f, 0.2f), p(0.0f, 0.46f), a_back, 0.12f * a_r);
                break;
            case 9:  // a coin
                c.Ring(p(0.0f, 0.0f), 0.7f * a_r, a_ink, 0.17f * a_r), shape({ { 0.0f, -0.46f }, { 0.3f, 0.0f }, { 0.0f, 0.46f }, { -0.3f, 0.0f } }, { 0.0f, 0.0f });
                break;
            default:  // a leaf
                shape({ { 0.72f, -0.74f }, { 0.66f, -0.1f }, { 0.4f, 0.32f }, { 0.0f, 0.5f }, { -0.38f, 0.4f }, { -0.5f, 0.02f }, { -0.32f, -0.36f }, { 0.1f, -0.62f } }, { 0.05f, -0.05f });
                c.Line(p(-0.74f, 0.78f), p(-0.36f, 0.36f), a_ink, 0.15f * a_r), c.Line(p(-0.36f, 0.36f), p(0.36f, -0.38f), a_back, 0.1f * a_r);
            }
        }

        // a mark of the player's own: a pin with its foot on the place, the picture in its head
        void Pin(Overlay::Sprites& c, int a_kind, V2 a_foot, float a_half, float a_in, float a_hot)
        {
            const float r = a_half * (0.6f + 0.4f * a_in) * (1.0f + 0.15f * a_hot);
            const V2    head{ a_foot.x, a_foot.y - r * 1.9f };
            const auto  drop = [&](float a_wide, Color a_color) {
                const float q = r + a_wide, foot = a_foot.y + a_wide * 1.6f - head.y, turn = std::acos(std::clamp(q / foot, 0.0f, 1.0f));  // where the lines to the foot touch the head
                V2          at[26];
                at[0] = { a_foot.x, head.y + foot };
                for (int i = 0; i < 25; ++i) { const float a = turn + (2.0f * std::numbers::pi_v<float> - 2.0f * turn) * static_cast<float>(i) / 24.0f; at[i + 1] = { head.x + std::sin(a) * q, head.y + std::cos(a) * q }; }
                c.Shape(at, head, Fade(a_color, a_in));
            };
            const bool plain = a_kind >= Notes::kPins;
            const auto col = plain ? kPinColours[std::clamp(a_kind - Notes::kPins, 0, Notes::kColours - 1)] : Rgb(110, 235, 215);
            drop(2.6f * r / 17.0f, Rgb(0, 0, 0, 200)), drop(0.0f, col);
            if (a_kind >= Notes::kPins + Notes::kPlain) return Sign(c, a_kind - Notes::kPins - Notes::kPlain, head, r * 0.76f, Fade(Rgb(250, 243, 226), a_in), Fade(col, a_in));
            if (plain) return c.Disc(head, r * 0.42f, Fade(Rgb(30, 25, 12, 230), a_in));
            c.Disc(head, r * 0.86f, Fade(Rgb(44, 41, 34), a_in));
            Icon(c, Kinds::Pictures()[static_cast<std::size_t>(a_kind)], true, head, r * 0.80f, Fade(0xFFFFFFFFu, a_in));
        }

        // what comes and goes on the screen by itself, kept from one drawing to the next (render thread)
        struct Fading
        {
            std::uint64_t                            visit = ~0ull;
            struct Shown { float in = 0.0f; bool over = false; };
            std::unordered_map<std::uint32_t, Shown> names;
            std::vector<float>                       worlds;
            // the strip: as wide as it is now, and where each kind stands (0: all of them, then by its number)
            struct Slide { float at = 0.0f, speed = 0.0f; void To(float a_to, float a_dt) { at = Glide(at, a_to, speed, 0.17f, a_dt); } };
            struct Cell { Slide x, y; float in = 0.0f, on = 1.0f, lit = 0.0f; };
            std::array<Cell, Kinds::kMost + 1>       cells{};
            Slide                                    strip[4];  // its middle, half its width, its top, a cell
            float                                    stripIn = 0.0f;
            struct { std::string name, under; RE::NiPoint3 at; float in = 0.0f; } tip;
            struct { std::string text; float in = 0.0f; } kindTip;
            float                                    kindX = 0.0f;
            Ask                                      ask;
            float                                    askIn = 0.0f, findLit = 0.0f, ring = 0.0f, wait = 0.0f, turn = 0.0f;
            std::uint64_t                            perf = ~0ull;
        } fading;

        // while a world is brought: a compass rose that turns by quarters, a light running round it
        void DrawWait(Overlay::Sprites& c, const Frame& f, float w, float h, float k)
        {
            Toward(fading.wait, !f.ready && f.waited > (f.scene ? 0.35f : 0.15f) ? 1.0f : 0.0f, f.dt, 0.09f);
            if (fading.wait <= 0.01f) return fading.turn = 0.0f, void();
            fading.turn += f.dt;
            constexpr float kPi = std::numbers::pi_v<float>;
            const auto  from = c.Now();
            const float r = 46.0f * k * (0.85f + 0.15f * fading.wait);
            const V2    o{ w * 0.5f, h * 0.5f };
            const auto  at = [&](float a_angle, float a_far) { return V2{ o.x + std::sin(a_angle) * a_far, o.y - std::cos(a_angle) * a_far }; };
            for (int i = 0; i < 6; ++i) c.Disc(o, r * (1.75f - 0.06f * static_cast<float>(i)), Rgb(12, 11, 9, 58));
            // the ring, its marks and the light on it: a head with a tail that fades
            c.Ring(o, r * 1.24f, Rgb(120, 108, 82, 120), 1.5f * k);
            for (int i = 0; i < 24; ++i) { const float a = static_cast<float>(i) * kPi / 12.0f; c.Line(at(a, r * (i % 6 ? 1.31f : 1.28f)), at(a, r * (i % 6 ? 1.37f : 1.44f)), Rgb(150, 136, 104, i % 6 ? 110 : 210), (i % 6 ? 1.5f : 2.5f) * k); }
            constexpr int kTail = 44;
            const float   head = fading.turn * 2.0f * kPi / 1.35f;
            for (int i = 0; i < kTail; ++i) {
                const float on = 1.0f - static_cast<float>(i) / kTail, a = head - static_cast<float>(i) * 0.062f;
                c.Line(at(a, r * 1.24f), at(a - 0.066f, r * 1.24f), Fade(kGold, on * on), (1.5f + 2.5f * on) * k);
            }
            c.Disc(at(head, r * 1.24f), 7.0f * k, Fade(kGold, 0.28f)), c.Disc(at(head, r * 1.24f), 3.6f * k, Rgb(255, 238, 190));
            // the rose: it swings past each quarter a little and comes back
            const float beat = fading.turn / 1.35f, part = beat - std::floor(beat), t = std::clamp((part - 0.25f) / 0.6f, 0.0f, 1.0f) - 1.0f;
            const float turn = (std::floor(beat) + 1.0f + t * t * (2.7f * t + 1.7f)) * kPi * 0.5f;
            const auto  point = [&](float a_angle, float a_long, float a_wide, Color a_light, Color a_dark) {
                const V2 tip = at(a_angle, a_long), left = at(a_angle - kPi * 0.25f, a_wide), right = at(a_angle + kPi * 0.25f, a_wide);
                const V2 one[]{ tip, left, o }, two[]{ tip, right, o };
                c.Shape(one, { (tip.x + left.x + o.x) / 3.0f, (tip.y + left.y + o.y) / 3.0f }, a_light), c.Shape(two, { (tip.x + right.x + o.x) / 3.0f, (tip.y + right.y + o.y) / 3.0f }, a_dark);
            };
            for (int i = 0; i < 4; ++i) point(turn + (static_cast<float>(i) + 0.5f) * kPi * 0.5f, r * 0.62f, r * 0.2f, Rgb(150, 136, 104), Rgb(92, 82, 62));
            for (int i = 0; i < 4; ++i) point(turn + static_cast<float>(i) * kPi * 0.5f, r * 1.08f, r * 0.24f, i ? Rgb(236, 226, 200) : Rgb(255, 206, 104), i ? Rgb(150, 138, 110) : Rgb(190, 132, 44));
            c.Disc(o, r * 0.12f, Rgb(24, 21, 16)), c.Disc(o, r * 0.065f, kGold);
            c.Dim(from, fading.wait);
        }

        void DrawStrip(Overlay::Sprites& c, const Frame& f, float w, float h, float k)
        {
            if (!f.ready && !f.scene) return;
            const bool  there = !f.kinds.empty(), first = fading.stripIn <= 0.0f;
            Toward(fading.stripIn, there ? 1.0f : 0.0f, f.dt, 0.08f);
            if (first && there) fading.stripIn = 1.0f;
            if (fading.stripIn <= 0.0f) return;
            const int   n = static_cast<int>(f.kinds.size());
            const auto  strip = StripAt(n, w, h, k);
            const auto& area = strip.area;
            auto&       now = fading.strip;
            if (there) {
                const float to[4]{ (area.x0 + area.x1) * 0.5f, (area.x1 - area.x0) * 0.5f, area.y0, strip.each };
                for (int i = 0; i < 4; ++i) if (first) now[i] = { to[i], 0.0f }; else now[i].To(to[i], f.dt);
            }
            std::array<int, Kinds::kMost + 1> place;  // of each kind on the strip as it will be
            place.fill(-1), place[0] = 0;
            for (int i = 0; i < n; ++i) place[static_cast<std::size_t>(f.kinds[static_cast<std::size_t>(i)].kind + 1)] = i + 1;
            const auto  whole = c.Now();
            const float each = now[3].at;
            const V2    corner{ now[0].at - now[1].at - 10 * k, now[2].at }, till{ now[0].at + now[1].at + 10 * k, area.y1 };
            c.RoundFill(corner, till, Rgb(18, 17, 14, 190), 8.0f * k);
            c.Clip(corner, till);
            const bool any = std::ranges::any_of(f.kinds, [](const auto& e) { return e.on; });
            for (int id = 0; id <= Kinds::kMost; ++id) {
                auto&     cell = fading.cells[static_cast<std::size_t>(id)];
                const int i = place[static_cast<std::size_t>(id)];
                if (i < 0 && cell.in <= 0.0f) continue;
                if (i >= 0) {  // those that stay slide to their new places, the new ones come where they will stand
                    const auto to = strip.At(i);
                    if (first || cell.in <= 0.0f) cell.x = { to.x, 0.0f }, cell.y = { to.y, 0.0f }, cell.in = first ? 1.0f : 0.0f, cell.on = i && !f.kinds[static_cast<std::size_t>(i - 1)].on ? 0.0f : 1.0f, cell.lit = 0.0f;
                    else cell.x.To(to.x, f.dt), cell.y.To(to.y, f.dt);
                }
                Toward(cell.in, i >= 0 ? 1.0f : 0.0f, f.dt, i >= 0 ? 0.16f : 0.08f);
                const bool on = i < 0 ? cell.on > 0.5f : i ? f.kinds[static_cast<std::size_t>(i - 1)].on : any;
                auto &     in = cell.on, &lit = cell.lit;
                Toward(in, on ? 1.0f : 0.0f, f.dt, 0.08f), Toward(lit, i >= 0 && i == f.kindLit ? 1.0f : 0.0f, f.dt, 0.05f);
                const float x = cell.x.at, y = cell.y.at, r = each * 0.40f * (0.92f + 0.13f * lit) * (0.7f + 0.3f * cell.in);
                const auto  before = c.Now();
                if (lit > 0.0f) c.RoundFill({ x - each * 0.5f, y - each * 0.5f + 2 * k }, { x + each * 0.5f, y + each * 0.5f - 2 * k }, Fade(Rgb(120, 98, 58, 150), lit), 6.0f * k);
                const Color tint = Rgb(255, 255, 255, static_cast<int>(70.0f + 185.0f * std::max(in, lit * 0.45f)));
                if (id == 0) {
                    const float d = each * 0.10f;  // four dots: all of them
                    for (const auto& [ax, ay] : { V2{ -1, -1 }, V2{ 1, -1 }, V2{ -1, 1 }, V2{ 1, 1 } }) c.RoundFill({ x + ax * d * 1.6f - d, y + ay * d * 1.6f - d }, { x + ax * d * 1.6f + d, y + ay * d * 1.6f + d }, Fade(kInk, static_cast<float>(tint >> 24) / 255.0f), d * 0.5f);
                } else if (id - 1 == Kinds::kQuests) {
                    Diamond(c, { x, y }, r * 0.62f, Fade(kGold, static_cast<float>(tint >> 24) / 255.0f)), Diamond(c, { x, y }, r * 0.26f, Rgb(30, 25, 12, 230));
                } else if (!Icon(c, Kinds::Pictures()[static_cast<std::size_t>(id - 1)], !Settings::Get().legendLook, { x, y }, r, tint)) {
                    c.Ring({ x, y }, r * 0.6f, Fade(kInk, static_cast<float>(tint >> 24) / 255.0f), 2.0f * k);
                }
                if (id && in < 1.0f) c.Line({ x - each * 0.26f, y + each * 0.26f }, { x + each * 0.26f, y - each * 0.26f }, Fade(Rgb(225, 95, 75, 220), 1.0f - in), 2.0f * k);
                if (cell.in < 1.0f) c.Dim(before, cell.in);
            }
            c.Unclip();
            if (fading.stripIn < 1.0f) c.Dim(whole, fading.stripIn);
            if (!there) return fading.kindTip.in = 0.0f, void();
            std::string text;
            if (f.kindLit == 0) text = T(S::AllKinds);
            else if (f.kindLit > 0 && f.kindLit <= n) {
                const auto& e = f.kinds[static_cast<std::size_t>(f.kindLit - 1)];
                text = e.count ? std::format("{}: {}", Kinds::Name(e.kind), e.count) : Kinds::Name(e.kind);
            }
            if (!text.empty()) fading.kindTip.text = text, fading.kindX = strip.At(f.kindLit).x;
            Toward(fading.kindTip.in, text.empty() ? 0.0f : 1.0f, f.dt, 0.06f);
            if (const float in = fading.kindTip.in; in > 0.01f) {
                const float size = 23.0f * k, small_ = 17.0f * k;
                const char* how = f.pad ? "" : T(S::KindTip);
                const float wide = std::max(Fonts::Width(fading.kindTip.text, size), Fonts::Width(how, small_)), high = size * 1.3f + (*how ? small_ * 1.35f : 0.0f);
                const float x = std::clamp(fading.kindX - wide * 0.5f, 24.0f * k, w - wide - 24.0f * k), top = area.y0 - high - 14.0f * k;
                const auto  from = c.Now();
                c.RoundFill({ x - 12 * k, top - 4 * k }, { x + wide + 12 * k, top + high + 4 * k }, Rgb(18, 17, 14, 225), 6.0f * k);
                c.Text(size, { x + (wide - Fonts::Width(fading.kindTip.text, size)) * 0.5f, top }, kInk, fading.kindTip.text);
                if (*how) c.Text(small_, { x + (wide - Fonts::Width(how, small_)) * 0.5f, top + size * 1.3f }, kDim, how);
                c.Dim(from, in);
            }
        }

        void DrawFind(Overlay::Sprites& c, const Frame& f, float w, float k)
        {
            if (!f.ready && !f.scene) return;
            const auto& s = f.find;
            const auto  box = FindAt(w, k);
            Toward(fading.findLit, s.lit || s.open ? 1.0f : 0.0f, f.dt, 0.06f);
            c.RoundFill({ box.x0, box.y0 }, { box.x1, box.y1 }, Rgb(18, 17, 14, static_cast<int>(180.0f + 50.0f * fading.findLit)), 8.0f * k);
            const V2 o{ box.x0 + 22 * k, (box.y0 + box.y1) * 0.5f - 2 * k };
            c.Ring(o, 7.0f * k, kDim, 2.2f * k), c.Line({ o.x + 5.2f * k, o.y + 5.2f * k }, { o.x + 11 * k, o.y + 11 * k }, kDim, 2.6f * k);
            const float size = 23.0f * k, x = box.x0 + 42 * k, y = box.y0 + 7 * k;
            if (!s.open || s.text.empty()) c.Text(size, { x + (s.open ? 6 * k : 0.0f), y }, Fade(kDim, 0.85f), T(S::FindPlace));
            if (!s.open && !f.pad) c.Text(size, { box.x1 - 28 * k, y }, Fade(kDim, 0.7f), "F");
            if (s.open) {
                const float wide = Fonts::Width(s.text, size), over = std::max(wide - (box.x1 - x - 14 * k), 0.0f);
                c.Clip({ x - 2 * k, box.y0 }, { box.x1 - 8 * k, box.y1 });
                c.Text(size, { x - over, y }, kInk, s.text);
                const float blink = 0.5f + 0.5f * std::sin(f.opened * 6.0f);
                if (!f.pad) c.Fill({ x - over + wide + 2 * k, y + 2 * k }, { x - over + wide + 4 * k, y + size * 1.1f }, Fade(kInk, 0.25f + 0.75f * blink));
                c.Unclip();
            }
            if (s.in <= 0.01f) return;
            const auto  from = c.Now();
            const int   rows = static_cast<int>(s.rows.size());
            const float slide = (1.0f - s.in) * -10.0f * k;
            const auto  last = RowAt(std::max(rows, 1), w, k);
            c.RoundFill({ box.x0, box.y1 + 5 * k + slide }, { box.x1, last.y0 + 5 * k + slide }, Rgb(18, 17, 14, 230), 8.0f * k);
            const auto  line = [&](float a_size, float a_x, float a_y, Color a_color, std::string_view a_text) { Name(c, a_size, std::round(a_x), std::round(a_y) + slide, a_color, a_text); };
            if (!rows) line(21.0f * k, x, RowAt(0, w, k).y0 + 6 * k, kDim, T(S::FoundNone));
            for (int i = 0; i < rows; ++i) {
                const auto& row = s.rows[static_cast<std::size_t>(i)];
                const auto  at = RowAt(i, w, k);
                const float ty = at.y0 + slide, letters = 21.0f * k, small_ = 17.0f * k;
                if (s.first + i == s.at) c.RoundFill({ at.x0 + 5 * k, ty }, { at.x1 - 5 * k, at.y1 + slide }, Rgb(120, 98, 58, 170), 5.0f * k);
                Icon(c, row.type, false, { at.x0 + 24 * k, ty + 19 * k }, 14.0f * k, Rgb(255, 255, 255, row.known ? 255 : 130));
                const float where = row.where.empty() ? 0.0f : Fonts::Width(row.where, small_) + 14 * k;
                c.Clip({ at.x0 + 42 * k, ty }, { at.x1 - 14 * k - where, at.y1 + slide });
                line(letters, at.x0 + 46 * k, at.y0 + 7 * k, row.known ? kInk : kDim, row.name);
                c.Unclip();
                if (where > 0.0f) line(small_, at.x1 - where - 2 * k, at.y0 + 10 * k, Fade(kGold, 0.75f), row.where);
            }
            if (s.total > rows && rows > 0) {
                const float y0 = RowAt(0, w, k).y0 + slide, all = last.y0 + slide - y0, part = static_cast<float>(rows) / static_cast<float>(s.total), begin = static_cast<float>(s.first) / static_cast<float>(s.total);
                c.RoundFill({ box.x1 - 5 * k, y0 + all * begin }, { box.x1 - 2 * k, y0 + all * begin + std::max(all * part, 12 * k) }, Fade(kDim, 0.7f), 1.5f * k);
            }
            c.Dim(from, s.in);
        }

        void DrawPick(Overlay::Sprites& c, const Frame& f, float w, float h, float k)
        {
            if (f.pick.in <= 0.01f || !f.ready) return;
            const auto from = c.Now();
            float      x, y;
            f.now.ToScreen(f.pick.at.x, f.pick.at.y, f.pick.at.z, x, y);
            const auto box = PickAt(x, y, w, h, k);
            // where it will stand
            c.Ring({ x, y }, 9.0f * k, Rgb(0, 0, 0, 170), 5.0f * k), c.Ring({ x, y }, 9.0f * k, Rgb(110, 235, 215), 2.5f * k), c.Disc({ x, y }, 2.5f * k, Rgb(110, 235, 215));
            c.RoundFill({ box.area.x0, box.area.y0 }, { box.area.x1, box.area.y1 }, kPanel, 8.0f * k);
            const int  kind = f.pick.lit >= 0 && f.pick.lit < static_cast<int>(Picks().size()) ? PickKind(f.pick.lit) : -2;
            const auto text = std::string(kind == -2 ? T(S::PickTitle) : kind == -1 ? T(S::PickDestination) : kind >= Notes::kPins ? PinName(kind) : Kinds::Name(kind));
            c.Text(23.0f * k, { box.area.x0 + box.each * 0.42f, box.area.y0 + 9.0f * k }, kind == -2 ? kDim : kInk, text);
            for (int i = 0; i < static_cast<int>(Picks().size()); ++i) {
                const auto at = box.At(i);
                const int  what = PickKind(i);
                if (i == f.pick.lit) c.RoundFill({ at.x - box.each * 0.48f, at.y - box.each * 0.48f }, { at.x + box.each * 0.48f, at.y + box.each * 0.48f }, Rgb(120, 98, 58, 210), 6.0f * k);
                if (what < 0) Diamond(c, at, 13.0f * k, Rgb(0, 0, 0, 200)), Diamond(c, at, 11.0f * k, Rgb(110, 235, 215)), Diamond(c, at, 4.6f * k, Rgb(30, 25, 12, 230));
                else if (what >= Notes::kPins + Notes::kPlain) {
                    const auto col = kPinColours[what - Notes::kPins];
                    c.Disc(at, 17.5f * k, Rgb(0, 0, 0, 200)), c.Disc(at, 16.0f * k, col), Sign(c, what - Notes::kPins - Notes::kPlain, at, 12.0f * k, Rgb(250, 243, 226), col);
                } else if (what >= Notes::kPins) Pin(c, what, { at.x, at.y + 16.0f * k }, 11.0f * k, 1.0f, 0.0f);
                else Icon(c, Kinds::Pictures()[static_cast<std::size_t>(what)], true, at, 19.0f * k, 0xFFFFFFFFu);
            }
            c.Line({ box.area.x0 + 12 * k, box.area.y0 + box.each * 1.98f }, { box.area.x1 - 12 * k, box.area.y0 + box.each * 1.98f }, Fade(kDim, 0.35f), 1.0f * k);
            c.Dim(from, f.pick.in);
        }

        void DrawLands(Overlay::Sprites& c, const Frame& f, float w, float h, float k)
        {
            if (!f.lands.can || f.lands.in <= 0.01f) return;
            const auto  from = c.Now();
            const int   n = static_cast<int>(f.lands.rows.size());
            const auto  box = LandsAt(n, w, h, k);
            c.RoundFill({ box.area.x0, box.area.y0 }, { box.area.x1, box.area.y1 }, kPanel, 8.0f * k);
            for (int i = 0; i < n; ++i) {
                const auto& row = f.lands.rows[static_cast<std::size_t>(i)];
                const auto  at = box.At(i);
                const float y = (at.y0 + at.y1) * 0.5f, size = 22.0f * k;
                if (i == f.lands.at) c.RoundFill({ at.x0 + 3 * k, at.y0 + 1 * k }, { at.x1 - 3 * k, at.y1 - 1 * k }, Rgb(120, 98, 58, 190), 5.0f * k);
                if (row.here) Arrow(c, { at.x0 + 20 * k, y }, 9.0f * k, 0.7f, Rgb(255, 255, 255));
                if (row.quest) Diamond(c, { at.x1 - 20 * k, y }, 7.0f * k, kGold), Diamond(c, { at.x1 - 20 * k, y }, 2.8f * k, Rgb(30, 25, 12, 230));
                c.Clip({ at.x0 + 34 * k, at.y0 }, { at.x1 - (row.quest ? 32 * k : 8 * k), at.y1 });
                c.Text(size, { at.x0 + 38 * k, at.y0 + 6 * k }, row.shown ? kGold : kInk, row.name);
                c.Unclip();
            }
            c.Dim(from, f.lands.in);
        }

        // ---- the detailed log on the map, as Detailed MiniMap has it: what the map costs, a second's worth
        struct Perf
        {
            std::atomic<float> update = 0.0f, display = 0.0f;  // ms, the last frame's
        } perf;
        struct Timed
        {
            std::atomic<float>&                   to;
            std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
            explicit Timed(std::atomic<float>& a_to) : to(a_to) {}
            ~Timed() { to = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count(); }
        };

        void DrawPerf(Overlay::Sprites& c, const Frame& f, float h, float k)
        {
            struct Mean
            {
                float sum = 0.0f, most = 0.0f, mean = 0.0f, max = 0.0f;
                int   n = 0;
                void  Take(float a) { sum += a, most = std::max(most, a), ++n; }
                void  Tell() { mean = n ? sum / static_cast<float>(n) : 0.0f, max = most, sum = most = 0.0f, n = 0; }
            };
            struct Row
            {
                std::string label, first, second;
                Color       colour, numbers;
                float       share = -1.0f, size = 1.0f, gap = 0.0f;  // a head: this much of the bar; of the text's; the room over it, in rows
            };
            static Mean             frames, update, display, picture, gpu;
            static std::vector<Row> rows;
            static float            since = 0.0f;
            static int              drawn = 0, was = 0;
            const auto t = Render::Told();
            if (f.dt > 0.0f) frames.Take(f.dt * 1000.0f);
            update.Take(perf.update), display.Take(perf.display);
            if (t.pictures != was) {
                if (was) drawn += t.pictures - was;
                was = t.pictures, picture.Take(t.cpuMs), gpu.Take(t.gpuMs);
            }
            const Color plain = Rgb(228, 225, 214), dim = Rgb(150, 148, 140), gold = Rgb(240, 200, 110), bad = Rgb(240, 110, 90), blue = Rgb(110, 180, 245), green = Rgb(135, 215, 125), brown = Rgb(215, 180, 130);
            if ((since += f.dt) >= 1.0f || rows.empty() || fading.perf != f.scene * 2 + (f.ready ? 1 : 0)) {
                const float second = std::max(since, 0.001f);
                for (auto* m : { &frames, &update, &display, &picture, &gpu }) m->Tell();
                since = 0.0f, fading.perf = f.scene * 2 + (f.ready ? 1 : 0);
                const auto  held = Render::Held(reinterpret_cast<ID3D11Device*>(RE::BSGraphics::Renderer::GetDevice()));
                const float whole = std::max(frames.mean, 0.01f), cpu = update.mean + display.mean;
                const float card = gpu.mean * static_cast<float>(drawn) / second * whole / 1000.0f;  // (a picture is drawn only when something has moved)
                const auto  mb = [](std::size_t a) { return std::format("{:.0f} MB", static_cast<double>(a) / 1048576.0); };
                const auto  head = [&](const char* a_name, std::string a_value, std::string a_more, Color a_colour, float a_share) { rows.push_back({ a_name, std::move(a_value), std::move(a_more), a_colour, a_colour, a_share, 1.15f, 0.55f }); };
                const auto  timed = [&](const char* a_name, const Mean& a, float a_much) { rows.push_back({ a_name, std::format("{:.2f}", a.mean), std::format("{:.2f}", a.max), plain, a.max >= a_much ? bad : plain }); };
                const auto  fact = [&](const char* a_name, std::string a_value) { rows.push_back({ a_name, "", std::move(a_value), dim, plain }); };
                rows.clear();
                rows.push_back({ "Detailed WorldMap", "", frames.mean > 0.0f ? std::format("{:.0f} fps   {:.1f} ms", 1000.0f / whole, whole) : "", gold, plain, -1.0f, 1.1f });
                rows.push_back({ "ms a frame", "mean", "max", dim, dim });
                head("CPU", std::format("{:.2f} ms", cpu), std::format("{:.1f}%", cpu / whole * 100.0f), blue, cpu / whole);
                timed("Map update", update, 4.0f), timed("Drawing", display, 4.0f), timed("   3D picture, one redraw", picture, 3.0f);
                head("GPU", std::format("{:.2f} ms", card), std::format("{:.1f}%", card / whole * 100.0f), green, card / whole);
                timed("3D picture, one redraw", gpu, 8.0f);
                fact("   redrawn a second", std::format("{:.0f}", static_cast<float>(drawn) / second));
                fact("   whole, the worst", std::format("{}, {:.1f} ms", t.wholes, t.wholeMost)), fact("   moved, the worst", std::format("{}, {:.1f} ms", t.strips, t.stripMost));
                fact("   triangles / draw calls", std::format("{:.1f}M / {}", static_cast<double>(t.triangles) / 1.0e6, t.calls));
                const auto all = held.models + held.land + held.screens + held.ahead;
                head("Video memory", "", mb(all), brown, held.room ? static_cast<float>(static_cast<double>(all) / static_cast<double>(held.room)) : -1.0f);
                fact("Models", mb(held.models)), fact("Land: heights, snow, roads", mb(held.land)), fact("Pictures and shadows", mb(held.screens));
                if (held.ahead) fact("The next world, read ahead", mb(held.ahead));
                if (held.room) rows.push_back({ "The whole game / allowed", "", std::format("{:.1f} / {:.1f} GB", static_cast<double>(held.game) / 1073741824.0, static_cast<double>(held.room) / 1073741824.0), dim, held.game > held.room ? bad : plain });
                head("World", "", f.ready ? f.title : "loading", gold, -1.0f);
                fact("Lands / things standing", std::format("{} / {}k", held.lands, held.things / 1000));
                fact("Models / shared between lands", std::format("{} / {}", held.kinds, held.shared));
                fact("On the disk (packed)", mb(held.files)), fact("In the game's memory", mb(held.own));
                drawn = 0;
            }
            const float size = 17.0f * k, line = size * 1.2f, pad = 12.0f * k, column = 62.0f * k, bar = 3.0f * k;
            float       width = 290.0f * k, height = 0.0f;
            for (const auto& row : rows) {
                const float text = size * row.size;
                width = std::max(width, Fonts::Width(row.label, text) + (row.first.empty() ? Fonts::Width(row.second, text) : column + Fonts::Width(row.first, text)) + 18.0f * k);
                height += line * (row.size + row.gap) + (row.share >= 0.0f ? bar * 2.0f : 0.0f);
            }
            const float left = 16.0f * k + pad, edge = left + width, top = std::min(16.0f * k, h - height - pad * 2.0f);
            c.RoundFill({ left - pad, top }, { edge + pad, top + height + pad * 2.0f }, Rgb(12, 13, 16, 220), 7.0f * k);
            float y = top + pad;
            for (const auto& row : rows) {
                const float text = size * row.size;
                y += line * row.gap;
                c.Text(text, { left, y }, row.colour, row.label);
                if (!row.first.empty()) c.Text(text, { edge - column - Fonts::Width(row.first, text), y }, row.colour == dim ? dim : row.share >= 0.0f ? row.numbers : plain, row.first);
                c.Text(text, { edge - Fonts::Width(row.second, text), y }, row.numbers, row.second);
                y += line * row.size;
                if (row.share >= 0.0f) {
                    c.RoundFill({ left, y }, { edge, y + bar }, Rgb(255, 255, 255, 28), bar * 0.5f);
                    c.RoundFill({ left, y }, { left + std::max(width * std::min(row.share, 1.0f), bar), y + bar }, row.colour, bar * 0.5f);
                    y += bar * 2.0f;
                }
            }
        }

        void DrawAll(Overlay::Sprites& c, const Frame& f, float w, float h, float k)
        {
            if (fading.visit != f.visit) fading = {}, fading.visit = f.visit;
            const auto& s = Settings::Get();
            const auto& v = f.now;
            if (f.ready) {
                const float half = IconHalf(v, k), edge = 80.0f * k;
                struct At { float x, y; bool on; };
                std::vector<At> at(f.marks.size());
                const auto      whole = [&](float a) { return a + (std::round(a) - a) * f.rest; };
                const auto      put = [&](const RE::NiPoint3& p) {
                    At    a{};
                    float dx, dy;
                    v.ToScreen(p.x, p.y, p.z, a.x, a.y), Render::Whole(v, p.x, p.y, p.z, dx, dy);
                    a.x += dx * f.rest, a.y += dy * f.rest;
                    a.on = a.x > -edge && a.x < w + edge && a.y > -edge && a.y < h + edge;
                    return a;
                };
                for (std::size_t i = 0; i < f.marks.size(); ++i) if (f.marks[i].in > 0.0f) at[i] = put(f.marks[i].at);
                // the worlds' own names, seen from far: first of all, the towns' keep clear of them
                struct Land { const std::string* name; float size, x, y, wide, in; };
                std::vector<Land>                 lands;
                std::vector<std::array<float, 4>> taken;
                if (const float far_ = std::clamp((v.range - 70000.0f) / 30000.0f, 0.0f, 1.0f); far_ > 0.0f)
                    for (std::size_t i = 0; i < f.worlds.size(); ++i) {
                        const auto& world = f.worlds[i];
                        fading.worlds.resize(f.worlds.size());
                        Toward(fading.worlds[i], world.name != f.title ? 1.0f : 0.0f, f.dt, 0.15f);
                        const auto  p = put({ world.x, world.y, -8000.0f });
                        const float size = (world.from ? std::lerp(24.0f, 16.0f, std::clamp((v.range - 150000.0f) / 300000.0f, 0.0f, 1.0f)) : 27.0f) * k, wide = Fonts::Width(world.name, size), x = p.x - std::round(wide * 0.5f), y = p.y + std::round(8.0f * k), in = far_ * fading.worlds[i];
                        if (in <= 0.01f || x < -wide * 2.0f || x > w + wide || y < 0.0f || y > h) continue;
                        lands.push_back({ &world.name, size, x, y, wide, in });
                        if (in > 0.5f) taken.push_back({ x, y, x + wide, y + size * 1.2f });
                    }
                // the names of towns, where no other is written already: their clouds under the icons, themselves over them
                struct Called { const Mark* mark; float size, x, y, in; };
                std::vector<Called> called;
                if (s.names) {
                    for (std::size_t n = f.marks.size(); n-- > 0;) {
                        const auto& m = f.marks[n];
                        const bool  hold = Capital(m.type);
                        if (!at[n].on || (!hold && (m.type < 1 || m.type > (v.range > 240000.0f ? 1 : 3))) || m.in <= 0.0f || m.name.empty()) { if (!fading.names.empty()) fading.names.erase(m.id); continue; }
                        auto& [in, over] = fading.names[m.id];
                        const float size = (hold || m.type == 1 ? 21.0f : 18.0f) * k, wide = Fonts::Width(m.name, size), x = at[n].x - std::round(wide * 0.5f);
                        const float room = (in > 0.5f ? 4.0f : 12.0f) * k;  // one that is there gives way later than another comes
                        // under its icon, or over it if something is written there. It does not jump: it goes, and comes on the other side
                        const auto  line = [&](bool a_over) { return a_over ? at[n].y - whole(half * 1.05f + size * 1.2f) : at[n].y + whole(half * 1.2f); };
                        const auto  boxAt = [&](bool a_over) { const float y0 = line(a_over); return std::array<float, 4>{ x - room, y0, x + wide + room, y0 + size * 1.2f }; };
                        const auto  freeAt = [&](bool a_over) { const auto b0 = boxAt(a_over); return !std::ranges::any_of(taken, [&](const auto& b) { return b[0] < b0[2] && b[2] > b0[0] && b[1] < b0[3] && b[3] > b0[1]; }); };
                        if (in <= 0.01f) over = !freeAt(false) && freeAt(true);
                        const bool  free = freeAt(over);
                        const float y = line(over);
                        const auto  box = boxAt(over);
                        if (free) taken.push_back(box);
                        Toward(in, free && static_cast<int>(n) != f.hover && static_cast<int>(n) != f.found ? 1.0f : 0.0f, f.dt, 0.10f);
                        if (in > 0.01f) called.push_back({ &m, size, x, y, in * m.in }), Cloud(c, size, x, y, wide, in * m.in * s.iconOpacity);
                    }
                }
                for (int pass = 0; pass < 2; ++pass) {  // the one pointed at on top
                    for (std::size_t i = 0; i < f.marks.size(); ++i) {
                        const auto& m = f.marks[i];
                        if ((m.hot > 0.0f) != (pass == 1) || m.in <= 0.0f) continue;
                        if (!at[i].on) continue;
                        const float seen = (s.iconOpacity + (1.0f - s.iconOpacity) * m.hot) * m.in, r = half * (1.0f + 0.25f * m.hot) * (0.6f + 0.4f * m.in);
                        if (!Icon(c, m.type, m.known, { at[i].x, at[i].y }, r, Fade(0xFFFFFFFFu, seen * (1.0f - 0.22f * m.struck * (1.0f - m.hot))))) {
                            c.Disc({ at[i].x, at[i].y }, r * 0.7f, Fade(Rgb(15, 14, 12, 230), seen));
                            c.Ring({ at[i].x, at[i].y }, r * 0.7f, Fade(m.known ? kInk : kDim, seen), 2.0f * k);
                        }
                        if (m.struck > 0.01f) Strike(c, { at[i].x, at[i].y }, r, m.struck, seen);
                    }
                }
                // the one looked for
                Toward(fading.ring, f.found >= 0 ? 1.0f : 0.0f, f.dt, 0.12f);
                if (f.found >= 0 && f.found < static_cast<int>(f.marks.size()) && at[static_cast<std::size_t>(f.found)].on) {
                    const auto& p = at[static_cast<std::size_t>(f.found)];
                    const float pulse = 0.5f + 0.5f * std::sin(f.opened * 3.5f);
                    c.Ring({ p.x, p.y }, half * (1.35f + 0.22f * pulse) * (2.0f - fading.ring), Fade(kGold, (0.95f - 0.45f * pulse) * fading.ring), 2.5f * k);
                }
                for (const auto& n : called) Name(c, n.size, n.x, n.y, Fade(n.mark->known ? kInk : kDim, s.iconOpacity * n.in), n.mark->name);
                for (const auto& l : lands) Cloud(c, l.size, l.x, l.y, l.wide, l.in), Name(c, l.size, l.x, l.y, Fade(kGold, 0.95f * l.in), *l.name);
                for (int pass = 0; pass < 2; ++pass)  // the player's own marks: the one pointed at on top
                    for (std::size_t i = 0; i < f.notes.size(); ++i)
                        if (const auto& n = f.notes[i]; n.in > 0.01f && (static_cast<int>(i) == f.hoverNote) == (pass == 1))
                            if (const auto p = put(n.at); p.on) Pin(c, n.kind, { p.x, p.y }, half, n.in, n.hot);
                // quest targets and the own mark: off the screen, at its edge
                for (std::size_t i = 0; i < f.aims.size(); ++i) {
                    if (f.aims[i].in <= 0.0f) continue;
                    const auto  from = c.Now();
                    auto        p = put(f.aims[i].at);
                    const float in = 46.0f * k, foot = f.kinds.empty() ? 70.0f * k : h - StripAt(static_cast<int>(f.kinds.size()), w, h, k).area.y0 + 24.0f * k, r = 14.0f * k * (0.6f + 0.4f * f.aims[i].in) * (static_cast<int>(i) == f.hoverAim ? 1.25f : 1.0f);
                    const bool  away = p.x < in || p.y < in || p.x > w - in || p.y > h - foot;
                    const Color col = f.aims[i].own ? Rgb(110, 235, 215) : kGold;
                    if (away) {
                        const float dx = p.x - w * 0.5f, dy = p.y - h * 0.5f, q = std::min((w * 0.5f - in) / std::max(std::abs(dx), 1.0f), (h * 0.5f - (dy > 0.0f ? foot : in)) / std::max(std::abs(dy), 1.0f));
                        p.x = w * 0.5f + dx * q, p.y = h * 0.5f + dy * q;
                        Arrow(c, { p.x, p.y }, 12.0f * k, std::atan2(dx, -dy), Rgb(0, 0, 0, 190), 2.0f * k);
                        Arrow(c, { p.x, p.y }, 12.0f * k, std::atan2(dx, -dy), col);
                        c.Dim(from, f.aims[i].in);
                        continue;
                    }
                    Diamond(c, { p.x, p.y }, r + 3.0f * k, Rgb(0, 0, 0, 200));
                    Diamond(c, { p.x, p.y }, r, col);
                    Diamond(c, { p.x, p.y }, r * 0.42f, Rgb(30, 25, 12, 230));
                    c.Dim(from, f.aims[i].in);
                }
                if (f.home.there) {
                    const auto  p = put(f.home.at);
                    const float r = 19.0f * k * s.arrowSize;
                    if (p.on) {
                        Arrow(c, { p.x, p.y }, r, f.home.heading - v.yaw, Rgb(0, 0, 0, static_cast<int>(220.0f * f.there)), 2.6f * k);
                        Arrow(c, { p.x, p.y }, r, f.home.heading - v.yaw, Rgb(255, 255, 255, static_cast<int>(255.0f * f.there)));
                    }
                }
                // what is pointed at, in words
                {
                    auto&             tip = fading.tip;
                    const int         mark = f.hover >= 0 ? f.hover : f.hoverAim < 0 ? f.found : -1;
                    const auto*       m = mark >= 0 ? &f.marks[static_cast<std::size_t>(mark)] : nullptr;
                    const auto*       a = !m && f.hoverAim >= 0 ? &f.aims[static_cast<std::size_t>(f.hoverAim)] : nullptr;
                    const auto*       n = f.hoverNote >= 0 ? &f.notes[static_cast<std::size_t>(f.hoverNote)] : nullptr;
                    const std::string name = f.ask.what != Ask::What::kNone || f.pick.in > 0.3f ? "" : n ? NoteName(n->kind) : m && m->in > 0.0f ? m->name : a ? a->name : "";
                    if (!name.empty()) {
                        if (tip.name != name && tip.in > 0.35f) tip.in = 0.35f;
                        tip.name = name, tip.under = n || !m ? "" : !m->known ? T(S::Undiscovered) : m->cleared ? T(S::Cleared) : m->own == 1 ? T(S::Struck) : "", tip.at = n ? n->at : m ? m->at : a->at;
                    }
                    Toward(tip.in, name.empty() ? 0.0f : 1.0f, f.dt, 0.06f);
                    if (const auto p = put(tip.at); tip.in > 0.01f && p.on) {
                        const auto  from = c.Now();
                        const float size = 25.0f * k, small_ = 19.0f * k, wide = std::max(Fonts::Width(tip.name, size), Fonts::Width(tip.under, small_)), high = size * 1.3f + (tip.under.empty() ? 0.0f : small_ * 1.25f);
                        // its letters lie on whole pixels once it has come, and it glides there as one piece
                        const float x = std::clamp(p.x - std::round(wide * 0.5f), std::round(20.0f * k), std::max(std::round(w - wide - 20.0f * k), std::round(20.0f * k)));
                        const float y = (p.y + half * 1.5f + high > (f.kinds.empty() ? h - 116.0f * k : StripAt(static_cast<int>(f.kinds.size()), w, h, k).area.y0 - 12.0f * k) ? p.y - whole(half * 1.5f + high) : p.y + whole(half * 1.5f)) + (1.0f - tip.in) * 6.0f * k;
                        c.RoundFill({ x - 12 * k, y - 4 * k }, { x + wide + 12 * k, y + high + 4 * k }, Rgb(18, 17, 14, 215), 6.0f * k);
                        Name(c, size, x + std::round((wide - Fonts::Width(tip.name, size)) * 0.5f), y, kInk, tip.name);
                        if (!tip.under.empty()) Name(c, small_, x + std::round((wide - Fonts::Width(tip.under, small_)) * 0.5f), y + std::round(size * 1.25f), kDim, tip.under);
                        c.Dim(from, tip.in);
                    }
                }
                if (f.pad && f.ask.what == Ask::What::kNone) {
                    const bool on = f.hover >= 0 || f.hoverAim >= 0 || f.hoverNote >= 0;
                    c.Ring({ w * 0.5f, h * 0.5f }, 17.0f * k, Rgb(0, 0, 0, 160), 5.0f * k);
                    c.Ring({ w * 0.5f, h * 0.5f }, 17.0f * k, on ? kGold : kInk, 2.5f * k);
                }
            }
            // the title, the keys
            if (!f.title.empty()) {
                const float size = 38.0f * k, wide = Fonts::Width(f.title, size), x = std::round((w - wide) * 0.5f), y = std::round(22.0f * k);
                Cloud(c, size, x, y, wide, 0.85f);
                Write(c, size, x, y, f.lands.lit || f.lands.in > 0.5f ? kGold : kInk, f.title);
                if (f.lands.can) {  // there is a list under it
                    const float r = 7.0f * k, ax = x + wide + 22.0f * k, ay = y + size * 0.68f, up = 1.0f - 2.0f * f.lands.in;
                    const V2    at[]{ { ax - r, ay - r * 0.5f * up }, { ax + r, ay - r * 0.5f * up }, { ax, ay + r * 0.6f * up } };
                    c.Shape(at, { ax, ay - r * 0.1f * up }, f.lands.lit || f.lands.in > 0.5f ? kGold : kDim);
                }
            }
            {
                const bool local = GetModuleHandleW(L"DetailedMiniMap.dll") != nullptr;  // its local map, over this one
                const auto text = f.pad ? std::format("A  {}      L3  {}      LS  {}      RS  {}      LT / RT  {}      Y  {}      R3  {}      RB  {}      ◄ ► X  {}      {}B  {}", T(S::HintSelect), T(S::HintStrike), T(S::HintMove), T(S::HintTurn), T(S::HintZoom), T(S::HintPlayer), T(S::HintReset), T(S::HintFind), T(S::HintKinds), f.lands.can ? std::format("LB  {}      ", T(S::HintLands)) : std::string(), T(S::HintClose)) :
                                          std::format("{}  {}      X  {}      {}  {}      {}  {}      R  {}      F  {}      {}{}M  {}", T(S::KeyLeft), T(S::HintClick), T(S::HintStrike), T(S::KeyRight), T(S::HintTurn),
                                              T(S::KeySpace), T(S::HintPlayer), T(S::HintReset), T(S::HintFind), f.lands.can ? std::format("Q  {}      ", T(S::HintLands)) : std::string(), local ? std::format("L  {}      ", T(S::HintLocal)) : std::string(), T(S::HintClose));
                float       size = 21.0f * k;
                size *= std::min(1.0f, (w - 40.0f * k) / std::max(Fonts::Width(text, size), 1.0f));  // (all of it in one line)
                // darker towards the bottom, with no edge of its own
                constexpr int kSteps = 30;
                for (int i = 0; i < kSteps; ++i) {
                    const auto line = [&](int n) { return std::round(h - 130.0f * k * (1.0f - static_cast<float>(n) / kSteps)); };
                    const float in = std::min(1.0f, static_cast<float>(i + 1) / kSteps * 1.7f);
                    c.Fill({ 0.0f, line(i) }, { w, line(i + 1) }, Fade(Rgb(10, 9, 8, 130), in * in * (3.0f - 2.0f * in)));
                }
                Write(c, size, w * 0.5f - Fonts::Width(text, size) * 0.5f, h - 42.0f * k, Fade(kInk, 0.82f), text);
            }
            DrawWait(c, f, w, h, k);
            DrawStrip(c, f, w, h, k);
            DrawFind(c, f, w, k);
            DrawPick(c, f, w, h, k);
            DrawLands(c, f, w, h, k);
            if (f.ask.what != Ask::What::kNone) fading.ask = f.ask;
            Toward(fading.askIn, f.ask.what != Ask::What::kNone ? 1.0f : 0.0f, f.dt, 0.06f);
            if (fading.askIn > 0.01f) {
                const auto& ask = fading.ask;
                const auto  from = c.Now();
                const auto  b = BoxOf(ask, w, h, k);
                c.RoundFill({ b.x0, b.y0 }, { b.x1, b.y1 }, kPanel, 8.0f * k);
                const float size = 26.0f * k;
                c.Text(size, { w * 0.5f - Fonts::Width(ask.text, size) * 0.5f, b.y0 + 22.0f * k }, kInk, ask.text);
                for (int i = 0; i < b.buttons; ++i) {
                    const bool  lit = i == f.askLit || (f.pad && i == 0);
                    std::string text = ask.what == Ask::What::kTell ? "OK" : i == 1 ? T(S::No) : ask.what == Ask::What::kTravel ? T(S::Yes) : ask.what == Ask::What::kDelete ? T(S::Delete) : T(S::MarkOffYes);
                    if (f.pad) text = std::format("{}  {}", i == 0 ? "A" : "B", text);
                    c.RoundFill({ b.bx[i][0], b.by0 }, { b.bx[i][1], b.by1 }, lit ? Rgb(120, 98, 58, 255) : Rgb(52, 48, 39, 255), 5.0f * k);
                    c.Text(22.0f * k, { (b.bx[i][0] + b.bx[i][1] - Fonts::Width(text, 22.0f * k)) * 0.5f, b.by0 + 7.0f * k }, kInk, text);
                }
                c.Dim(from, fading.askIn);
            }
            if (s.debugLog) DrawPerf(c, f, h, k);
        }

        void Display()  // in the menu's own drawing: the game's cursor comes over it
        {
            std::shared_ptr<const Frame> held;
            {
                std::scoped_lock guard(frameLock);
                held = frame;
            }
            const auto [w, h] = Screen();
            const auto data = RE::BSGraphics::Renderer::GetRendererDataSingleton();
            const auto device = reinterpret_cast<ID3D11Device*>(RE::BSGraphics::Renderer::GetDevice());
            const auto context = data ? reinterpret_cast<ID3D11DeviceContext*>(data->context) : nullptr;
            if (!held || !held->has || !device || !context || w <= 0.0f || LocalOver()) return;
            const auto& f = *held;
            const float k = h / 1080.0f;
            IconsUp(device, context);
            const auto picture = f.ready ? Render::Frame(device, context, f.now, f.goal, f.vx, f.vy, f.look, f.weather) : nullptr;
            static std::pair<std::uint64_t, std::uint64_t> was{};
            if (was.first != f.visit) lastPicture.Reset(), still.Reset();
            else if (was.second != f.scene && lastPicture) {
                still.Reset();
                Microsoft::WRL::ComPtr<ID3D11Resource>  from;
                Microsoft::WRL::ComPtr<ID3D11Texture2D> shown, kept;
                lastPicture->GetResource(&from);
                if (SUCCEEDED(from.As(&shown))) {
                    D3D11_TEXTURE2D_DESC t;
                    shown->GetDesc(&t);
                    t.BindFlags = D3D11_BIND_SHADER_RESOURCE, t.MiscFlags = 0, t.CPUAccessFlags = 0, t.Usage = D3D11_USAGE_DEFAULT;
                    if (t.MipLevels == 1 && SUCCEEDED(device->CreateTexture2D(&t, nullptr, &kept)) && SUCCEEDED(device->CreateShaderResourceView(kept.Get(), nullptr, &still))) context->CopyResource(kept.Get(), shown.Get());
                }
            }
            was = { f.visit, f.scene };
            if (picture) lastPicture = static_cast<ID3D11ShaderResourceView*>(picture);
            static Overlay::Sprites sprites;
            static Clock::time_point first{};  // the picture there since
            sprites.Clear();
            // what is round the lands, in that light (Shader.h: SeaAt): until there is a picture
            const auto mix = [&](float a, float b) { return static_cast<int>(a + (b - a) * std::clamp(f.look.night, 0.0f, 1.0f)); };
            const auto wet = [&](int i, float a_day, float a_night) { return static_cast<int>(std::clamp(f.look.tint[i] * std::lerp(a_day, a_night, std::clamp(f.look.night, 0.0f, 1.0f)), 0.0f, 1.0f) * 255.0f); };
            const auto paper = f.ready && f.look.sea && f.look.tint[3] > 0.0f ? Rgb(wet(0, 1.08f, 0.62f), wet(1, 1.0f, 0.82f), wet(2, 0.86f, 1.24f)) : f.ready && !f.look.sea ? Rgb(16, 15, 14) : f.ready ? Rgb(mix(47, 27), mix(54, 44), mix(50, 73)) : Rgb(12, 11, 10);
            sprites.Fill({ 0.0f, 0.0f }, { w, h }, paper);
            if (picture) sprites.ImageQuad(picture, { 0.0f, 0.0f }, { w, 0.0f }, { w, h }, { 0.0f, h }, 0xFFFFFFFFu);
            if (!picture || f.opened < 0.05f) first = Clock::now();
            if (still) {
                const float t = std::clamp(std::chrono::duration<float>(Clock::now() - first).count() / 0.5f, 0.0f, 1.0f), left = 1.0f - t * t * (3.0f - 2.0f * t);
                sprites.ImageQuad(still.Get(), { 0.0f, 0.0f }, { w, 0.0f }, { w, h }, { 0.0f, h }, Fade(0xFFFFFFFFu, left));
                if (t >= 1.0f) still.Reset();
            } else if (const float in = std::chrono::duration<float>(Clock::now() - first).count() / 0.25f; in < 1.0f) sprites.Fill({ 0.0f, 0.0f }, { w, h }, Fade(paper, 1.0f - in));
            const auto on = sprites.Now();
            DrawAll(sprites, f, w, h, k);
            sprites.Dim(on, f.ui);
            sprites.Dim({}, f.shown);
            Overlay::Draw(sprites.batches, w, h);
        }

        class Menu final : public RE::IMenu
        {
        public:
            Menu()
            {
                using Flag = RE::UI_MENU_FLAGS;
                menuFlags.set(Flag::kPausesGame, Flag::kUsesCursor, Flag::kUsesMenuContext, Flag::kModal, Flag::kDisablePauseMenu, Flag::kCustomRendering);
                depthPriority = 3;  // as the game's
                inputContext = Context::kMenuMode;
            }
            void AdvanceMovie(float, std::uint32_t) override { const Timed time(perf.update); Update(); }
            void PostDisplay() override { const Timed time(perf.display); Display(); }
            RE::UI_MESSAGE_RESULTS ProcessMessage(RE::UIMessage& a_message) override
            {
                if (a_message.type == RE::UI_MESSAGE_TYPE::kShow && !ready) {  // first the world has to stand still: that menu asks for this one again
                    Still(true);
                    return RE::UI_MESSAGE_RESULTS::kIgnore;  // (the game drops a menu that says so, as if it had never been)
                }
                if (a_message.type == RE::UI_MESSAGE_TYPE::kHide || a_message.type == RE::UI_MESSAGE_TYPE::kForceHide) Closed(a_message.type == RE::UI_MESSAGE_TYPE::kHide);
                return RE::IMenu::ProcessMessage(a_message);
            }

        private:
            // it goes by the game's name: whoever takes it for the game's own and looks into that finds nothing there, not other memory
            std::byte nothing[0x30800]{};
        };

        // in the place of the game's creator of its map: ours where there is a world to show
        RE::IMenu* Create()
        {
            const auto player = RE::PlayerCharacter::GetSingleton();
            Home       home;
            ChooseLand();
            if (Settings::Get().enabled && !std::exchange(passOnce, false) && player && Making::Has() && HereOf(player, home)) {
                Making::Bring();
                const auto ui = RE::UI::GetSingleton();
                focusQuest = (ui && ui->IsMenuOpen(RE::JournalMenu::MENU_NAME)) || (ready && focusQuest);
                return new Menu();
            }
            if (ready) Still(false);
            return gameMap();
        }

        // The closed map's last picture, over the world that goes on already. The first pictures of the world after it has not been
        // drawn for a while are not as they should be: Community Shaders leaves the clouds' shadows out until it has the whole sky
        // anew (three frames: CloudCaptureWindow), and takes the first one for the map's still (State::Reset). They pass unseen
        // under this, which is no map to anybody, and then it fades
        class ByeMenu final : public RE::IMenu
        {
        public:
            ByeMenu()
            {
                using Flag = RE::UI_MENU_FLAGS;
                menuFlags.set(Flag::kAlwaysOpen, Flag::kRequiresUpdate, Flag::kAllowSaving, Flag::kDontHideCursorWhenTopmost);
                depthPriority = 4;  // over the map's: it may be the game's own that comes
                inputContext = Context::kNone;
            }
            static RE::IMenu* Create() { return new ByeMenu(); }
            void              AdvanceMovie(float, std::uint32_t) override {}
            void              PostDisplay() override
            {
                static constexpr int   kFrames = 8;     // of the world, unseen...
                static constexpr float kHold = 0.10f;   // ...and seconds at least
                static constexpr float kFade = 0.20f;
                std::shared_ptr<Frame> f;
                {
                    std::scoped_lock guard(frameLock);
                    f = bye;
                }
                const auto now = Clock::now();
                if (f != of) of = f, frames = 0, began = last = now, fades = {};
                const auto seconds = [&](Clock::time_point a_from) { return std::chrono::duration<float>(now - a_from).count(); };
                if (++frames > kFrames && seconds(began) >= kHold && fades == Clock::time_point{}) fades = now;
                const float gone = fades == Clock::time_point{} ? 0.0f : std::clamp(seconds(fades) / kFade, 0.0f, 1.0f);
                const auto [w, h] = Screen();
                if (!f || !lastPicture || gone >= 1.0f || w <= 0.0f || map.open) {
                    std::scoped_lock guard(frameLock);
                    if (bye == f) {
                        bye.reset(), of.reset();
                        if (const auto queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(kBye, RE::UI_MESSAGE_TYPE::kHide, nullptr);
                    }
                    return;
                }
                f->dt = std::min(seconds(last), 0.1f), last = now;
                static Overlay::Sprites sprites;
                sprites.Clear();
                sprites.ImageQuad(lastPicture.Get(), { 0.0f, 0.0f }, { w, 0.0f }, { w, h }, { 0.0f, h }, 0xFFFFFFFFu);
                const auto on = sprites.Now();
                DrawAll(sprites, *f, w, h, h / 1080.0f);
                sprites.Dim(on, f->ui * std::clamp(1.0f - seconds(began) / 0.16f, 0.0f, 1.0f));
                sprites.Dim({}, f->shown * (1.0f - gone * gone * (3.0f - 2.0f * gone)));
                Overlay::Draw(sprites.batches, w, h);
            }

        private:
            std::shared_ptr<Frame> of;
            Clock::time_point      began{}, last{}, fades{};
            int                    frames = 0;
        };

        // Nothing to be seen: while it is open the game shows its last picture of the world in place of drawing it, as under its
        // own pause menu. The picture is taken in the first frame such a menu is there, and that must not be the map: under a menu
        // of that name others draw the world otherwise (Community Shaders: without its shadows), and it flashes when that ends.
        // So this one opens first, asks for the map once the picture is there, and goes along with it
        class StillMenu final : public RE::IMenu
        {
        public:
            StillMenu()
            {
                using Flag = RE::UI_MENU_FLAGS;
                menuFlags.set(Flag::kPausesGame, Flag::kFreezeFrameBackground, Flag::kDontHideCursorWhenTopmost);
                depthPriority = 2;
                inputContext = Context::kNone;
            }
            ~StillMenu() override { ready = false; }
            static RE::IMenu* Create() { return new StillMenu(); }
            void              AdvanceMovie(float, std::uint32_t) override
            {
                if (++frames >= 2) Ask();  // (another menu may keep this one from being displayed)
                if (const auto ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen(RE::MapMenu::MENU_NAME)) alone = 0;
                else if (++alone > 60) alone = 0, Still(false);  // the map did not come: the game must not stay so
            }
            void PostDisplay() override { Ask(); }

        private:
            void Ask()
            {
                if (std::exchange(asked, true)) return;
                ready = true;
                if (const auto queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(RE::MapMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kShow, nullptr);
            }
            int  frames = 0, alone = 0;
            bool asked = false;
        };

        // ---- the progress, over whatever is on the screen
        class BarMenu final : public RE::IMenu
        {
        public:
            BarMenu()
            {
                using Flag = RE::UI_MENU_FLAGS;
                menuFlags.set(Flag::kAlwaysOpen, Flag::kRequiresUpdate, Flag::kAllowSaving, Flag::kDontHideCursorWhenTopmost);
                depthPriority = 11;
                inputContext = Context::kNone;
            }
            static RE::IMenu* Create() { return new BarMenu(); }
            void              AdvanceMovie(float, std::uint32_t) override {}
            void              PostDisplay() override
            {
                using Making::State;
                const auto now = Making::Now();
                static State was = State::kNone;
                static float shown = 0.0f;
                if (now != was) {
                    if (was == State::kWorking) readyAt = Clock::now();
                    was = now;
                }
                const float since = std::chrono::duration<float>(Clock::now() - readyAt).count();
                const bool  working = now == State::kWorking, after = !working && readyAt != Clock::time_point{} && since < 5.0f;
                if (!Settings::Get().showBar || !(working || after)) {
                    shown = 0.0f;
                    if (now != State::kWorking)  // it is there only while there is something to tell
                        if (const auto queue = RE::UIMessageQueue::GetSingleton()) queue->AddMessage(kBar, RE::UI_MESSAGE_TYPE::kHide, nullptr);
                    return;
                }
                const auto [w, h] = Screen();
                if (w <= 0.0f || h <= 0.0f) return;
                const float done = working ? Making::Done() : 1.0f, k = h / 1080.0f, alpha = working ? 1.0f : std::clamp((5.0f - since) / 1.0f, 0.0f, 1.0f);
                shown = working ? shown + (done - shown) * 0.12f : 1.0f;
                const bool  bad = now == State::kFailed;
                const auto  text = working ? std::format("{}   {}%", T(S::Building), static_cast<int>(done * 100.0f)) : std::string(T(bad ? S::BuildFailed : S::Built));
                const float wide = 460.0f * k, x = w - wide - 36.0f * k, y = 34.0f * k;
                static Overlay::Sprites sprites;
                sprites.Clear();
                sprites.RoundFill({ x - 18 * k, y - 12 * k }, { x + wide + 18 * k, y + 58 * k }, Fade(Rgb(16, 15, 13, 215), alpha), 8.0f * k);
                sprites.Text(23.0f * k, { x, y - 4 * k }, Fade(bad ? Rgb(240, 120, 95) : kInk, alpha), text);
                sprites.RoundFill({ x, y + 33 * k }, { x + wide, y + 43 * k }, Fade(Rgb(60, 56, 46, 255), alpha), 5.0f * k);
                if (shown > 0.02f && !bad) sprites.RoundFill({ x, y + 33 * k }, { x + wide * std::clamp(shown, 0.0f, 1.0f), y + 43 * k }, Fade(kGold, alpha), 5.0f * k);
                Overlay::Draw(sprites.batches, w, h);
            }
        };

        // ---- the keys
        class InputSink final : public RE::BSTEventSink<RE::InputEvent*>
        {
        public:
            RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) override
            {
                const auto ui = RE::UI::GetSingleton();
                for (auto event = a_event ? *a_event : nullptr; event; event = event->next) {
                    const auto device = event->GetDevice();
                    const auto stick = event->AsThumbstickEvent();
                    if (device == RE::INPUT_DEVICE::kGamepad) {
                        if (!stick || std::hypot(stick->xValue, stick->yValue) > 0.3f) input.pad = true;
                    } else if (device == RE::INPUT_DEVICE::kKeyboard || device == RE::INPUT_DEVICE::kMouse) {
                        input.pad = false;
                    }
                    if (!map.open || LocalOver() || (ui && ui->IsMenuOpen(RE::Console::MENU_NAME)) || (SKSEMenuFramework::IsInstalled() && SKSEMenuFramework::IsAnyBlockingWindowOpened()) || map.closing) continue;
                    if (const auto move = event->AsMouseMoveEvent()) {
                        input.rawX += static_cast<float>(move->mouseInputX), input.rawY += static_cast<float>(move->mouseInputY);
                        continue;
                    }
                    if (stick) {
                        (stick->IsLeft() ? input.leftStick : input.rightStick) = { stick->xValue, stick->yValue };
                        continue;
                    }
                    const auto button = event->AsButtonEvent();
                    if (!button) continue;
                    const auto id = button->GetIDCode();
                    const bool down = button->IsDown(), held = button->IsPressed();
                    if (device == RE::INPUT_DEVICE::kMouse) {
                        if (id == 0) input.left = held, input.pressed = input.pressed || down, input.released = input.released || button->IsUp();
                        else if (id == 1) input.right = held, input.rightPressed = input.rightPressed || down;
                        else if (id == 2) input.strike = input.strike || down;
                        else if (id == 8 && down) ++input.wheel;
                        else if (id == 9 && down) --input.wheel;
                    } else if (device == RE::INPUT_DEVICE::kKeyboard && map.find.open) {
                        switch (id) {
                        case 1: case 15: input.no = input.no || down; break;
                        case 28: case 156: input.yes = input.yes || down; break;
                        case 14: input.back = held; break;
                        case 200: if (down) ++input.up; break;
                        case 208: if (down) --input.up; break;
                        case 201: if (down) input.up += kRows; break;
                        case 209: if (down) input.up -= kRows; break;
                        default: if (down) input.typed += Typed(id); break;
                        }
                    } else if (device == RE::INPUT_DEVICE::kKeyboard && (map.lands.open || map.pick.open) && (id == 200 || id == 208 || id == 203 || id == 205)) {
                        if (down) input.up += id == 200 ? 1 : id == 208 ? -1 : 0, input.side += id == 205 ? 1 : id == 203 ? -1 : 0;
                    } else if (device == RE::INPUT_DEVICE::kKeyboard) {
                        switch (id) {
                        case 16: input.lands = input.lands || down; break;  // Q
                        case 33: input.find = input.find || down; break;  // F
                        case 45: input.strike = input.strike || down; break;  // X
                        case 17: case 200: input.pan[0] = held; break;  // W, up
                        case 30: case 203: input.pan[1] = held; break;
                        case 31: case 208: input.pan[2] = held; break;
                        case 32: case 205: input.pan[3] = held; break;
                        case 13: case 78: if (down) ++input.wheel; break;  // +
                        case 12: case 74: if (down) --input.wheel; break;
                        case 1: case 15: input.no = input.no || down; break;                 // Esc, Tab
                        case 28: case 18: case 156: input.yes = input.yes || down; break;    // Enter, E
                        case 19: input.reset = input.reset || down; break;                   // R
                        case 57: case 199: input.self = input.self || down; break;           // Space, Home
                        default:
                            if (down && (id == 50 || Event(button, false))) Close();
                            else if (down && (id == 38 || Event(button, true)) && !GetModuleHandleW(L"DetailedMiniMap.dll")) GameMap();
                        }
                    } else if (device == RE::INPUT_DEVICE::kGamepad) {
                        switch (id) {
                        case 0x1000: input.yes = input.yes || down; break;
                        case 0x2000: input.no = input.no || down; break;
                        case 0x8000: input.self = input.self || down; break;
                        case 0x0040: input.strike = input.strike || down; break;  // the left stick pressed
                        case 0x0080: input.reset = input.reset || down; break;  // the right stick pressed
                        case 0x0200: input.find = input.find || down; break;    // RB
                        case 0x0100: input.lands = input.lands || down; break;  // LB
                        case 0x4000: input.toggle = input.toggle || down; break;  // X: the kind chosen on the strip
                        case 0x0001: if (down) ++input.up; break;
                        case 0x0002: if (down) --input.up; break;
                        case 0x0004: if (down) --input.side; break;
                        case 0x0008: if (down) ++input.side; break;
                        case 0x0009: input.out = held; break;
                        case 0x000A: input.in = held; break;
                        default: break;
                        }
                    }
                }
                return RE::BSEventNotifyControl::kContinue;
            }

        private:
            static bool Event(const RE::ButtonEvent* a_button, bool a_local)
            {
                const auto  events = RE::UserEvents::GetSingleton();
                const auto& name = a_button->QUserEvent();
                return events && !name.empty() && name == (a_local ? events->localMap : events->quickMap);
            }
            // the game's own map instead (it has the local map)
            static void GameMap()
            {
                map.gameMap = true;
                Close();
            }
        };

        class MenuSink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
        {
        public:
            RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
            {
                if (a_event && a_event->opening && (map.open || ready) && a_event->menuName == RE::CursorMenu::MENU_NAME) WatchPointer();  // before it is drawn
                if (a_event && !a_event->opening && a_event->menuName == RE::LoadingMenu::MENU_NAME && Settings::Get().otherLands != 1) LandsChanged();
                return RE::BSEventNotifyControl::kContinue;
            }
        };

        // the journal's Miscellaneous entry: active or not is known to the journal alone (made by it, no form: "$MISCELLANEOUS")
        struct JournalHook
        {
            static void thunk(RE::JournalMenu* a_this, float a_interval, std::uint32_t a_time)
            {
                func(a_this, a_interval, a_time);
                auto&        list = a_this->GetRuntimeData().questsTab.titleList;
                RE::GFxValue entries;
                if (!list.IsObject() || !list.GetMember("entryList", &entries) || !entries.IsArray()) return;
                for (std::uint32_t i = 0; i < entries.GetArraySize(); ++i) {
                    RE::GFxValue entry, text, active;
                    if (!entries.GetElement(i, &entry) || !entry.IsObject() || !entry.GetMember("text", &text) || !text.IsString() || std::string_view(text.GetString()) != "$MISCELLANEOUS" || !entry.GetMember("active", &active) || !active.IsBool()) continue;
                    if (auto& s = Settings::Get(); s.miscShown != active.GetBool()) s.miscShown = active.GetBool(), Settings::Save();
                    return;
                }
            }
            static inline REL::Relocation<decltype(thunk)> func;
        };
    }

    void Install()
    {
        REL::Relocation<std::uintptr_t> journal{ RE::VTABLE_JournalMenu[0] };
        JournalHook::func = journal.write_vfunc(0x5, JournalHook::thunk);
    }

    void Register()
    {
        ReadGiven();
        std::thread(DrawIcons).detach();
        static InputSink sink;
        if (const auto devices = RE::BSInputDeviceManager::GetSingleton()) devices->AddEventSink(&sink);
        const auto ui = RE::UI::GetSingleton();
        if (!ui) return;
        ui->Register(kBar, BarMenu::Create);
        ui->Register(kStill, StillMenu::Create);
        ui->Register(kBye, ByeMenu::Create);
        static MenuSink menus;
        ui->AddEventSink<RE::MenuOpenCloseEvent>(&menus);
        const auto it = ui->menuMap.find(RE::MapMenu::MENU_NAME);
        if (it == ui->menuMap.end() || !it->second.create) {
            logger::error("map: the game has no map menu to take the place of");
            return;
        }
        gameMap = it->second.create;
        it->second.create = Create;
    }

    void ShowProgress()
    {
        SKSE::GetTaskInterface()->AddUITask([] {
            const auto ui = RE::UI::GetSingleton();
            const auto queue = RE::UIMessageQueue::GetSingleton();
            if (ui && queue && Settings::Get().showBar && !ui->IsMenuOpen(kBar)) queue->AddMessage(kBar, RE::UI_MESSAGE_TYPE::kShow, nullptr);
        });
    }

    void WorldChanged()
    {
        SKSE::GetTaskInterface()->AddUITask([] { Render::Rest(true); });
    }

    void OnGameLoaded()
    {
        if (Making::Now() == Making::State::kWorking) ShowProgress();
        SKSE::GetTaskInterface()->AddTask([] { leftAt = {}; });  // another game: the map opens on the character
        LandsChanged();
    }

    void LandsChanged()
    {
        SKSE::GetTaskInterface()->AddTask([] {
            if (map.open) return;  // the next time it opens
            ChooseLand();
            if (Settings::Get().enabled && Settings::Get().keepLoaded) Making::Bring();
        });
    }
}
