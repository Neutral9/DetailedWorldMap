#pragma once

#include "Lang.h"

// the kinds of markers the strip at the foot of the map switches
namespace Kinds
{
    struct Kind { const char *en, *ru; int icon; std::initializer_list<int> types; };  // RE::MARKER_TYPE
    inline const Kind kAll[]{
        { "Cities", "Города", 40, { 1, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54 } },
        { "Towns", "Посёлки", 2, { 2 } },
        { "Settlements", "Деревни", 3, { 3 } },
        { "Farms", "Фермы", 13, { 13 } },
        { "Sawmills", "Лесопилки", 14, { 14 } },
        { "Stables", "Конюшни", 21, { 21 } },
        { "Docks", "Причалы", 33, { 33 } },
        { "Forts", "Форты", 6, { 6 } },
        { "Nordic towers", "Нордские башни", 31, { 31 } },
        { "Imperial camps", "Лагеря Легиона", 16, { 16 } },
        { "Camps", "Лагеря", 5, { 5 } },
        { "Giant camps", "Лагеря великанов", 29, { 29 } },
        { "Orc strongholds", "Крепости орков", 28, { 28 } },
        { "Caves", "Пещеры", 4, { 4 } },
        { "Mines", "Шахты", 15, { 15 } },
        { "Nordic ruins", "Нордские руины", 7, { 7 } },
        { "Dwemer ruins", "Двемерские руины", 8, { 8 } },
        { "Dragon lairs", "Логова драконов", 12, { 12 } },
        { "Shacks", "Хижины", 30, { 30 } },
        { "Shipwrecks", "Кораблекрушения", 9, { 9 } },
        { "Groves", "Рощи", 10, { 10 } },
        { "Landmarks", "Примечательные места", 11, { 11 } },
        { "Standing stones", "Камни-хранители", 18, { 18 } },
        { "Shrines", "Святилища", 34, { 34 } },
        { "Temple of Miraak", "Храм Мирака", 53, { 53 } },
        { "Quest targets", "Цели заданий", 0, {} },
        // those only CoMAP's icons tell apart (Comap::Kind); the number is the game's icon if theirs is not there.
        // The settings keep a kind by its place here: new ones go to the end
        { "Hidden caches", "Тайники и сокровища", 11, {} },
        { "Animal dens", "Логова зверей", 4, {} },
        { "Falmer hives", "Ульи фалмеров", 4, {} },
        { "Ice caves", "Ледяные пещеры", 4, {} },
        { "Graveyards", "Кладбища", 7, {} },
        { "Reachmen", "Изгои", 5, {} },
        { "Snow Elf ruins", "Руины снежных эльфов", 7, {} },
        { "Redguard settlements", "Поселения редгардов", 3, {} },
        { "Ruined settlements", "Разрушенные поселения", 30, {} },
        { "Soul Cairn ruins", "Руины Каирна душ", 7, {} },
        { "Dwemer lifts", "Двемерские подъёмники", 8, {} },
        { "Inns", "Таверны", 3, {} },
        { "General stores", "Лавки", 3, {} },
        { "Mages", "Маги", 31, {} },
        { "Covens", "Ковены ведьм", 34, {} },
        { "Daedric ruins", "Даэдрические руины", 34, {} },
        { "Islands", "Острова", 11, {} },
        { "Battlefields", "Места сражений", 11, {} },
        { "Peaks", "Вершины", 26, {} },
        { "Prisons", "Тюрьмы", 6, {} },
        { "Fishing spots", "Рыбные места", 33, {} },
        { "Caravans", "Караваны", 5, {} },
        { "Checkpoints", "Заставы", 24, {} },
        { "Rieklings", "Риклинги", 5, {} },
        { "Guilds and orders", "Гильдии и ордена", 6, {} },
        { "Thalmor", "Талмор", 16, {} },
        { "Pirates", "Пираты", 9, {} },
        { "Books and knowledge", "Книги и знания", 11, {} },
        { "Shivering Isles", "Дрожащие острова", 10, {} },
        { "Ways to other lands", "Пути в другие земли", 24, {} },
        { "Smithies", "Кузницы", 3, {} },
        { "Alchemists", "Алхимики", 3, {} },
        { "Fletchers", "Лавки лучников", 3, {} },
        { "Tailors", "Портные", 3, {} },
        { "Markets and warehouses", "Рынки и склады", 3, {} },
        { "East Empire Company", "Восточная имперская компания", 3, {} },
        { "Fences", "Скупщики краденого", 3, {} },
        { "Banks", "Банки", 3, {} },
        { "Bakeries", "Пекарни", 3, {} },
        { "Companions", "Соратники", 6, {} },
        { "Thieves Guild", "Гильдия воров", 6, {} },
        { "Dark Brotherhood", "Тёмное Братство", 6, {} },
        { "Nightingales", "Соловьи", 6, {} },
        { "Vigil of Stendarr", "Дозорные Стендарра", 6, {} },
        { "Dawnguard", "Стража Рассвета", 6, {} },
        { "Castle Volkihar", "Замок Волкихар", 6, {} },
        { "Bards", "Барды", 6, {} },
        { "Greybeards", "Седобородые", 6, {} },
        { "Penitus Oculatus", "Пенитус Окулатус", 6, {} },
        { "Legacy of the Dragonborn", "Галерея Драконорождённого", 6, {} },
        { "Mage towers", "Башни магов", 31, {} },
        { "Crypts", "Склепы", 7, {} },
        { "Vampire clans", "Кланы вампиров", 7, {} },
        { "Karstaag", "Карстааг", 59, { 59 } },
        { "Great caverns", "Большие пещеры", 4, {} },
        { "Caves among roots", "Пещеры в корнях", 4, {} },
        { "Mineshafts", "Шахтные стволы", 15, {} },
        { "Akaviri ruins", "Акавирские руины", 7, {} },
        { "Ancient Imperial ruins", "Древние имперские руины", 7, {} },
        { "Ayleid ruins", "Айлейдские руины", 7, {} },
        { "Chantry of Auri-El", "Храм Ауриэля", 34, {} },
        { "Redguard ruins", "Руины редгардов", 7, {} },
        { "Breton settlements", "Поселения бретонцев", 3, {} },
        { "Cyrodiilic settlements", "Поселения Сиродила", 3, {} },
        { "Dunmer settlements", "Поселения данмеров", 3, {} },
        { "Argonian settlements", "Поселения аргониан", 3, {} },
        { "Bosmer settlements", "Поселения босмеров", 3, {} },
        { "Khajiit settlements", "Поселения каджитов", 3, {} },
        { "Old Nord settlements", "Старые нордские поселения", 3, {} },
        { "Ruined inns", "Разрушенные таверны", 30, {} },
        { "Soul Cairn towers", "Башни Каирна душ", 31, {} },
        { "Ways to the Soul Cairn", "Пути в Каирн душ", 24, {} },
        { "Oblivion gates", "Врата Обливиона", 24, {} },
        { "Oases and springs", "Оазисы и источники", 10, {} },
        { "Clearings", "Поляны", 23, { 23 } },
        { "Campfires", "Костры", 5, {} },
        { "Corsairs", "Корсары", 9, {} },
        { "Volcanoes", "Вулканы", 26, {} },
        { "Minotaur camps", "Лагеря минотавров", 29, {} },
        { "Xanmeers", "Ксанмиры", 7, {} },
        { "Border crossings", "Пограничные ворота", 24, {} },
        { "Shivering Isles: settlements", "Дрожащие острова: поселения", 3, {} },
        { "Shivering Isles: ruins", "Дрожащие острова: руины", 7, {} },
        { "Shivering Isles: gates", "Дрожащие острова: врата", 24, {} },
        { "Windmills", "Мельницы", 19, { 19 } },
        { "Lighthouses", "Маяки", 27, { 27 } },
        { "Imperial towers", "Имперские башни", 22, { 22 } },
        { "Stormcloak camps", "Лагеря Братьев Бури", 17, { 17 } },
        { "Smelters", "Плавильни", 20, { 20 } },
        { "Nordic dwellings", "Нордские жилища", 32, { 32 } },
        { "Passes", "Перевалы", 24, { 24 } },
        { "Rocks", "Скалы", 26, { 26 } },
        { "Altars", "Алтари", 25, { 25 } },
        { "Stones of Solstheim", "Камни Солстейма", 55, { 55 } },
        { "Telvanni towers", "Башни Телванни", 56, { 56 } },
        { "Castles and palaces", "Замки и дворцы", 39, { 35, 37, 39, 41, 43, 45, 47, 49, 51 } },
    };
    inline constexpr int kCount = static_cast<int>(std::size(kAll)), kQuests = 25;
    inline constexpr int kMost = 256;  // with those there is no name for here: icons of mods nobody has told of (Another)
    static_assert(kCount < kMost - 64);
    inline std::vector<std::string>& Others() { static std::vector<std::string> of; return of; }
    inline int                       Total() { return kCount + static_cast<int>(Others().size()); }

    // how they stand on the strip: what is alike side by side
    inline constexpr std::array<int, kCount> kOrder{ 0, 121, 1, 2, 33, 88, 89, 90, 91, 92, 93, 94, 34, 115, 18, 3, 110, 4, 5, 6, 111, 46, 37, 95, 38, 56, 57, 58, 59, 64, 60, 61, 62, 63, 7, 8, 112, 120, 48, 106, 45, 9, 113, 74, 51, 10, 101, 47, 31, 11, 104, 12, 49, 79, 39, 76, 50, 65, 66, 67, 68, 69, 70, 71, 72, 73, 75, 13, 80, 81, 29, 27, 28, 14, 82, 114, 15, 83, 84, 85, 32, 86, 87, 105, 24, 16, 36, 30, 77, 78, 35, 96, 97, 17, 40, 41, 98, 19, 52, 102, 42, 43, 20, 100, 99, 21, 116, 117, 44, 103, 22, 119, 23, 118, 26, 53, 54, 107, 108, 109, 55, 25 };
    inline std::vector<int> Order()  // the unnamed ones before the last two: the ways and the quests
    {
        std::vector<int> of(kOrder.begin(), kOrder.end() - 2);
        for (int i = kCount; i < Total(); ++i) of.push_back(i);
        of.insert(of.end(), kOrder.end() - 2, kOrder.end());
        return of;
    }

    inline std::array<int, kMost>& Pictures()  // the icon each is shown with there
    {
        static auto of = [] {
            std::array<int, kMost> t;
            t.fill(11);
            for (int i = 0; i < kCount; ++i) t[static_cast<std::size_t>(i)] = kAll[i].icon;
            return t;
        }();
        return of;
    }

    inline std::array<std::int16_t, 1024>& Table()
    {
        static auto of = [] {
            std::array<std::int16_t, 1024> t;
            t.fill(21);  // whatever else there is: a place worth a look
            for (int i = 0; i < kCount; ++i) for (const int type : kAll[i].types) t[static_cast<std::size_t>(type)] = static_cast<std::int16_t>(i);
            return t;
        }();
        return of;
    }
    inline int  Of(int a_type) { return a_type >= 0 && a_type < 1024 ? Table()[static_cast<std::size_t>(a_type)] : 21; }
    inline void Set(int a_type, int a_kind) { if (a_type >= 60 && a_type < 1024 && a_kind >= 0 && a_kind < Total() && a_kind != kQuests) Table()[static_cast<std::size_t>(a_type)] = static_cast<std::int16_t>(a_kind); }
    inline const char* Name(int a_kind) { return a_kind < kCount ? Lang::Kind(kAll[a_kind].en, kAll[a_kind].ru) : a_kind < Total() ? Others()[static_cast<std::size_t>(a_kind - kCount)].c_str() : ""; }

    // one more, for an icon there is no kind for: called as its mod calls it ("WTStonehollowMarker": Stonehollow)
    inline int Another(std::string_view a_icon)
    {
        if (a_icon.ends_with("Marker")) a_icon.remove_suffix(6);
        for (const std::string_view mod : { "ATLAS", "Atlas", "LOTD", "CUT", "COTN", "Holds", "Maslea", "EC", "BS", "WT" }) if (a_icon.starts_with(mod) && a_icon.size() > mod.size() + 2 && a_icon[mod.size()] >= 'A' && a_icon[mod.size()] <= 'Z') { a_icon.remove_prefix(mod.size()); break; }
        std::string name;
        for (std::size_t i = 0; i < a_icon.size(); ++i) {
            const bool big = a_icon[i] >= 'A' && a_icon[i] <= 'Z';
            if (i && big && !(a_icon[i - 1] >= 'A' && a_icon[i - 1] <= 'Z')) name += ' ';
            name += a_icon[i] == '_' ? ' ' : a_icon[i];
        }
        if (name.empty()) return -1;
        auto& all = Others();
        for (std::size_t i = 0; i < all.size(); ++i) if (all[i] == name) return kCount + static_cast<int>(i);
        if (Total() >= kMost) return -1;
        all.push_back(std::move(name));
        return Total() - 1;
    }
}
