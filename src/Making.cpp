#include "Making.h"

#include "Builder.h"
#include "Lands.h"
#include "Lang.h"
#include "Render.h"
#include "Settings.h"
#include "WorldMap.h"

#include <fstream>
#include <sstream>
#include <thread>

namespace Making
{
    namespace
    {
        std::atomic_int         only = -1;  // of lands the one that is shown alone; -1: all that lie side by side
        std::atomic_uint32_t    mix = 0;     // another one as lands are taken off the common map or put back
        std::uint32_t           Id() { return static_cast<std::uint32_t>(only + 2) + (only < 0 ? mix * 4096 : 0); }  // the map's id for Render
        constexpr float         kCell = 4096.0f;

        std::atomic<State>  state = State::kNone;
        std::atomic_bool    bringing = false;
        Builder::Progress   progress;
        std::mutex          lock;  // of the one below
        std::string         why;
        struct Land
        {
            Builder::Piece piece;
            std::string    name, ru;
            bool           alone = false;  // now
            std::string    mod;
            bool           placed = false;  // it has a place on the common map
            bool           minor = false;
            std::size_t    target = 0;
            int            at = 0;  // of the target's pieces
        };
        std::vector<Land>   lands;    // written once, before any thread
        std::vector<Mod>    mods;     // of those
        std::vector<Lying>  worlds;   // of those that are in the load order
        Builder::Source     source;   // written once, before any thread
        std::vector<Builder::Target> targets;

        std::filesystem::path Folder() { return std::filesystem::current_path() / "Data/SKSE/Plugins/DetailedWorldMap/World"; }

        // a name as the game has it (the system's code page, or UTF-8)
        std::filesystem::path Named(std::string_view a_name)
        {
            for (const auto& [page, flags] : { std::pair{ static_cast<UINT>(CP_UTF8), static_cast<DWORD>(MB_ERR_INVALID_CHARS) }, std::pair{ static_cast<UINT>(CP_ACP), DWORD{ 0 } } }) {
                const int n = MultiByteToWideChar(page, flags, a_name.data(), static_cast<int>(a_name.size()), nullptr, 0);
                if (n <= 0) continue;
                std::wstring wide(static_cast<std::size_t>(n), L'\0');
                MultiByteToWideChar(page, flags, a_name.data(), static_cast<int>(a_name.size()), wide.data(), n);
                return wide;
            }
            return {};
        }

        void Gather();
    }

    const std::vector<Mod>& Mods() { return mods; }
    void Apart()
    {
        bool other = false;
        for (auto& l : lands) {
            const bool alone = !l.placed || (!l.mod.empty() && Settings::Apart(l.mod));
            if (std::exchange(l.alone, alone) == alone) continue;
            other = true;
            for (auto& w : worlds) if (w.piece == &l.piece) w.alone = alone;
        }
        if (other) ++mix;
    }

    namespace
    {
        void Gather()
        {
            const auto data = RE::TESDataHandler::GetSingleton();
            const auto root = std::filesystem::current_path() / "Data";
            const auto archive = [&](std::string_view a_name) {
                std::error_code ec;
                auto            path = root / Named(a_name);
                if (std::filesystem::is_regular_file(path, ec) && std::ranges::find(source.archives, path) == source.archives.end()) source.archives.push_back(std::move(path));
            };
            // the archives the game is told of, then each plugin's own
            for (const auto key : { "sResourceArchiveList:Archive", "sResourceArchiveList2:Archive" }) {
                const auto  ini = RE::INISettingCollection::GetSingleton();
                const auto  s = ini ? ini->GetSetting(key) : nullptr;
                std::string list = s && s->GetType() == RE::Setting::Type::kString && s->GetString() ? s->GetString() : "";
                for (std::size_t at = 0; at < list.size();) {
                    const auto end = std::min(list.find(',', at), list.size());
                    auto       name = list.substr(at, end - at);
                    name.erase(0, name.find_first_not_of(' '));
                    name.erase(name.find_last_not_of(' ') + 1);
                    if (!name.empty()) archive(name);
                    at = end + 1;
                }
            }
            for (const auto name : { "Skyrim - Meshes0.bsa", "Skyrim - Meshes1.bsa" }) archive(name);
            // as Builder counts them: every loaded plugin, full and light, in the game's order
            for (const auto file : data->files) {
                if (!file || file->GetCompileIndex() == 0xFF) continue;
                const std::string name(file->GetFilename());
                source.plugins.push_back(root / Named(name));
                if (name.size() > 4) archive(name.substr(0, name.size() - 4) + ".bsa");
            }
            source.data = root;
            const auto find = [&](const Builder::Piece& p) { return data->LookupForm<RE::TESWorldSpace>(p.form, p.plugin); };
            auto       told = Lands::Read(root / "SKSE/Plugins/DetailedWorldMap/Lands", [](const std::string& a_text) { logger::warn("lands: {}", a_text); });
            // those that go by another mod: out without it, else first
            std::erase_if(told, [&](const Lands::Land& l) {
                if (l.with.empty()) return false;
                std::istringstream list(l.with);
                for (std::string name; std::getline(list, name, '|');) {
                    name.erase(0, name.find_first_not_of(' ')), name.erase(name.find_last_not_of(' ') + 1);
                    const auto file = name.empty() ? nullptr : data->LookupModByName(name);
                    if (file && file->GetCompileIndex() != 0xFF) return false;
                }
                return true;
            });
            std::ranges::stable_partition(told, [](const Lands::Land& l) { return !l.with.empty(); });
            std::vector<Builder::Piece> parts(std::begin(Builder::kParts), std::end(Builder::kParts));
            for (auto& p : parts) {  // the game's own worlds, where a mod has made more of one, or needs its place
                const auto form = find(p);
                const auto it = form ? std::ranges::find_if(told, [&](const Lands::Land& l) { return !l.with.empty() && !l.alone && find(l.piece) == form; }) : told.end();
                if (it == told.end()) continue;
                const auto dz = p.dz;
                const auto over = p.over, group = p.group;
                logger::info("lands: {:06X} as {} has it", p.form, it->mod);
                p = it->piece, p.over = over, p.group = group ? group : 1;  // (a sheet of its own, not one with Skyrim's)
                if (std::isnan(p.dz)) p.dz = dz;
            }
            targets.push_back({ parts, Folder() / "All" });
            for (const auto& p : parts) lands.push_back({ p, {}, {}, false, {}, true, false, 0, static_cast<int>(lands.size()) });
            for (auto& l : told) {
                const auto form = find(l.piece);
                if (!form || std::ranges::any_of(lands, [&](const Land& o) { return find(o.piece) == form; })) continue;  // (the mod is not there; told of twice)
                if (std::isnan(l.piece.dz)) {
                    // (with its parent's land comes its water: as Builder has it)
                    const auto sea = form->parentWorld && form->parentUseFlags.any(RE::TESWorldSpace::ParentUseFlag::kUseLandData) ? form->parentWorld->defaultWaterHeight : form->defaultWaterHeight;
                    l.piece.dz = std::abs(sea) < 200000.0f ? -14000.0f - sea : 0.0f;
                }
                lands.push_back({ l.piece, l.name, l.ru, l.alone, l.mod, !l.alone, l.minor, targets.size(), 0 });
                targets.push_back({ { l.piece }, Folder() / std::format("{}_{:06X}", Named(l.piece.plugin).string(), l.piece.form) });
                logger::info("lands: {} ({} {:06X}){}", form->GetFullName() ? form->GetFullName() : "", l.piece.plugin, l.piece.form, l.alone ? ", a map of its own" : "");
            }
            for (const auto& l : lands) if (const auto form = find(l.piece)) worlds.push_back({ &l.piece, form, l.name, l.ru, l.alone, l.placed, l.minor });
            for (const auto& w : worlds) {
                const auto& l = *std::ranges::find_if(lands, [&](const Land& o) { return &o.piece == w.piece; });
                if (l.mod.empty()) continue;
                auto it = std::ranges::find(mods, l.mod, &Mod::name);
                if (it == mods.end()) it = mods.insert(it, Mod{ l.mod, {}, false });
                it->lands.push_back(&w), it->placed = it->placed || l.placed;
            }
            std::ranges::sort(mods, {}, &Mod::name);
            Apart();
        }

        std::uint64_t MadeOf()
        {
            std::ifstream file(Folder() / "made.txt");
            std::uint64_t v = 0;
            file >> std::hex >> v;
            return v;
        }

        bool Whole()
        {
            std::error_code ec;
            const auto      there = [&](const std::filesystem::path& a_folder) { return std::filesystem::file_size(a_folder / "world.dmt", ec) > 1000 && !ec && std::filesystem::file_size(a_folder / "world.dmw", ec) > 1000 && !ec; };
            return !targets.empty() && there(targets.front().folder);  // (made.txt is written only once all are)
        }

        void Make(bool a_anew)
        {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            const auto of = Builder::Signature(source, targets);
            if (!a_anew && Whole() && MadeOf() == of) {
                logger::info("world: made before of the same files");
                state = State::kReady;
                return;
            }
            progress.done = 0.0f;
            state = State::kWorking;
            WorldMap::ShowProgress();
            std::error_code ec;
            std::filesystem::create_directories(Folder(), ec);
            std::filesystem::remove(Folder() / "made.txt", ec);  // half of it anew: not whole
            Builder::Result r;
            try {
                r = Builder::Build(source, targets, progress);
            } catch (const std::exception& e) {
                r.why = e.what();
            }
            if (!r.ok) {
                logger::error("world: not made: {}", r.why);
                std::scoped_lock guard(lock);
                why = r.why;
                state = State::kFailed;
                return;
            }
            std::ofstream(Folder() / "made.txt") << std::hex << of;
            logger::warn("world: made in {:.1f} s of {} plugins and {} archives: {} models, {} things, {} models not found, {:.0f} MB", r.seconds, source.plugins.size(), source.archives.size(), r.models, r.things, r.missing, static_cast<double>(r.bytes) / 1.0e6);
            // lands no longer on it, and the worlds as the mod's first version kept them
            std::vector<std::filesystem::path> old;
            for (const auto& e : std::filesystem::directory_iterator(Folder(), ec))
                if (e.is_directory(ec) && std::ranges::none_of(targets, [&](const auto& t) { return t.folder.filename() == e.path().filename(); })) old.push_back(e.path());
            for (const auto& path : old) {
                for (const auto name : { "world.dmt", "world.dmw" }) std::filesystem::remove(path / name, ec);
                std::filesystem::remove(path, ec);  // (only if nothing else is in it)
            }
            const bool shown = There();
            Render::Unload();
            WorldMap::WorldChanged();
            state = State::kReady;
            if (shown) Bring();
        }

        void Run(bool a_anew)
        {
            auto now = state.load();
            if (now == State::kChecking || now == State::kWorking || targets.empty()) return;
            state = State::kChecking;
            std::thread(Make, a_anew).detach();
        }
    }

    void Start()
    {
        if (targets.empty()) Gather();
        if (state == State::kNone) Run(false);
    }

    void Again()
    {
        if (targets.empty()) Gather();
        Run(true);
    }

    State Now() { return state; }
    float Done() { return progress.done; }

    std::string Why()
    {
        std::scoped_lock guard(lock);
        return why;
    }

    bool Has() { return state == State::kReady && !worlds.empty(); }
    bool There() { return Render::Ready() == Id(); }

    namespace
    {
    std::atomic_uint32_t ahead = 0;  // the id of the world read ahead

    // a_beside: next to the one shown, until it is taken
    void Read(int one, std::uint32_t id, bool a_beside)
    {
        std::vector<Render::Part> parts;
        if (one >= 0) {
            const auto& l = lands[static_cast<std::size_t>(one)];
            parts.push_back({ targets[l.target].folder, targets[l.target].parts, targets[l.target].parts.size() > 1 ? l.at : -1 });
        } else {
            for (std::size_t t = 0; t < targets.size(); ++t)
                if (std::ranges::any_of(lands, [&](const Land& l) { return l.target == t && !l.alone; })) parts.push_back({ targets[t].folder, targets[t].parts, -1 });
        }
        std::thread([id, a_beside, parts = std::move(parts)] {
            const auto start = std::chrono::steady_clock::now();
            const auto device = reinterpret_cast<ID3D11Device*>(RE::BSGraphics::Renderer::GetDevice());
            bool       ok = false;
            try {
                ok = device && Render::Load(device, parts, id, a_beside);
            } catch (const std::exception& e) {
                logger::error("world: {}", e.what());
            }
            if (ok) {
                const auto held = Render::Held();
                logger::info("world: {} in {:.0f} ms; on the GPU {} MB, {} lands, {} models ({} of them shared)", a_beside ? "read ahead" : "brought in", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), (a_beside ? held.ahead : held.models + held.land) >> 20, held.lands, held.kinds, held.shared);
            } else {
                logger::error("world: it could not be brought in");
                std::scoped_lock guard(lock);
                why = "the files could not be read";
                state = State::kFailed;
            }
            if (a_beside && ahead != id) Render::Drop();  // (not wanted meanwhile)
            bringing = false;
        }).detach();
    }
    }

    void Bring()
    {
        if (!Has() || There()) return;
        if (Render::Take(Id())) return ahead = 0, void();
        if (!bringing.exchange(true)) Read(only, Id(), false);
    }

    void Ahead(const Lying* a_one)
    {
        const auto it = a_one ? std::ranges::find_if(lands, [&](const Land& l) { return &l.piece == a_one->piece; }) : lands.end();
        if (it == lands.end()) return ahead = 0, Render::Drop();
        const int  one = static_cast<int>(it - lands.begin());
        const auto id = static_cast<std::uint32_t>(one + 2);  // (Id)
        if (!Has() || Render::Ready() == id || bringing.exchange(true)) return;
        ahead = id;
        Read(one, id, true);
    }

    const std::vector<Lying>& Worlds() { return worlds; }
    const char*               Name(const Lying& a_one)
    {
        const auto& told = Lang::Current() == Lang::kRu && !a_one.ru.empty() ? a_one.ru : a_one.name;
        const auto  own = told.empty() ? a_one.world->GetFullName() : told.c_str();
        return own ? own : "";
    }
    void                      Only(const Lying* a_one)
    {
        const auto it = a_one ? std::ranges::find_if(lands, [&](const Land& l) { return &l.piece == a_one->piece; }) : lands.end();
        only = it == lands.end() ? -1 : static_cast<int>(it - lands.begin());
    }
    bool                      Shows(const Lying& a_one) { return only < 0 ? !a_one.alone : a_one.piece == &lands[static_cast<std::size_t>(only.load())].piece; }
    const Lying*              OnlyOne()
    {
        if (only >= 0) for (const auto& w : worlds) if (Shows(w)) return &w;
        return nullptr;
    }

    const Lying* On(RE::TESWorldSpace* a_world)
    {
        using Use = RE::TESWorldSpace::ParentUseFlag;
        for (int i = 0; a_world && i < 8; ++i) {
            for (const auto& w : worlds) if (w.world == a_world) return &w;
            const bool same = a_world->parentUseFlags.any(Use::kUseLandData, Use::kUseLODData) || a_world->GetFormID() == 0x16D71;  // (Markarth: apart by its flags, not by its place)
            if (!same) break;
            a_world = a_world->parentWorld;
        }
        return nullptr;
    }

    const Lying* Above(RE::TESWorldSpace* a_world)
    {
        for (int i = 0; a_world && i < 8; ++i, a_world = a_world->parentWorld) if (const auto on = On(a_world)) return on;
        return nullptr;
    }

    bool Listed(const Lying& a_one) { return !a_one.alone || Shows(a_one); }

    const Lying* Under(const RE::NiPoint3& a_at)
    {
        const int x = static_cast<int>(std::floor(a_at.x / kCell)), y = static_cast<int>(std::floor(a_at.y / kCell));
        const Lying* found = nullptr;
        for (const auto& w : worlds) {
            const auto& p = *w.piece;
            if (!Listed(w) || x < p.x0 + p.dx || x > p.x1 + p.dx || y < p.y0 + p.dy || y > p.y1 + p.dy) continue;
            if (Shows(w)) return &w;  // (a realm of its own lies in its own numbers, over others)
            found = &w;
        }
        return found;
    }

    bool ToMap(RE::TESWorldSpace* a_world, RE::NiPoint3& a_at, bool a_any)
    {
        for (int i = 0; a_world && i < 4; ++i) {
            if (const auto on = On(a_world)) {
                if (!(a_any ? Listed(*on) : Shows(*on))) return false;
                const auto& p = *on->piece;
                const int   x = static_cast<int>(std::floor(a_at.x / kCell)), y = static_cast<int>(std::floor(a_at.y / kCell));
                if (x < p.x0 || x > p.x1 || y < p.y0 || y > p.y1) return false;
                a_at.x += static_cast<float>(p.dx) * kCell, a_at.y += static_cast<float>(p.dy) * kCell, a_at.z += p.dz;
                return true;
            }
            // a small world shown on its parent's map: where the game has it there
            const auto& o = a_world->worldMapOffsetData;
            if (!a_world->parentWorld || !a_world->parentUseFlags.any(RE::TESWorldSpace::ParentUseFlag::kUseMapData) || !(o.mapScale > 0.0f) || (o.mapOffsetX == 0.0f && o.mapOffsetY == 0.0f)) return false;
            // (Giant's Grove, behind Fallowstone Cave: the game's map has all of it at one wrong point, by Whiterun, while it is built where it lies)
            if (a_world->GetFormID() != 0x204C7) a_at.x = a_at.x * o.mapScale + o.mapOffsetX, a_at.y = a_at.y * o.mapScale + o.mapOffsetY, a_at.z = a_at.z * o.mapScale + o.mapOffsetZ;
            a_world = a_world->parentWorld;
        }
        return false;
    }

    const Lying* FromMap(RE::NiPoint3& a_at)
    {
        const int x = static_cast<int>(std::floor(a_at.x / kCell)), y = static_cast<int>(std::floor(a_at.y / kCell));
        for (const auto& w : worlds) {
            const auto& p = *w.piece;
            if (!Shows(w)) continue;
            if (x < p.x0 + p.dx || x > p.x1 + p.dx || y < p.y0 + p.dy || y > p.y1 + p.dy) continue;
            a_at.x -= static_cast<float>(p.dx) * kCell, a_at.y -= static_cast<float>(p.dy) * kCell, a_at.z -= p.dz;
            return &w;
        }
        return nullptr;
    }
}
