#include "Lang.h"

#include "Settings.h"

#include <fstream>

namespace Lang
{
    namespace
    {
        struct Text { const char *key, *en, *ru; };
        constexpr Text kTexts[]{
            { "Building", "Building the world map", "Строится карта мира" },
            { "Built", "The world map is ready", "Карта мира готова" },
            { "BuildFailed", "The world map could not be built", "Карту мира построить не удалось" },
            { "Undiscovered", "Undiscovered", "Не открыто" },
            { "Cleared", "Cleared", "Зачищено" },
            { "Travel", "Fast travel to {}?", "Переместиться: {}?" },
            { "Yes", "Yes", "Да" },
            { "No", "No", "Нет" },
            { "MarkOff", "Remove your destination?", "Убрать метку?" },
            { "MarkOffYes", "Remove", "Убрать" },
            { "Destination", "Your destination", "Ваша метка" },
            { "CannotTravel", "You cannot fast travel right now.", "Сейчас переместиться нельзя." },
            { "HintMove", "Move", "Двигать" },
            { "HintZoom", "Zoom", "Масштаб" },
            { "HintTurn", "Turn and tilt", "Повернуть и наклонить" },
            { "HintReset", "North up", "Вид по умолчанию" },
            { "HintClick", "Travel / set a mark", "Переместиться / метка" },
            { "HintPlayer", "To the character", "К персонажу" },
            { "HintClose", "Close", "Закрыть" },
            { "HintLocal", "Local map", "Местная карта" },
            { "HintSelect", "Select", "Выбрать" },
            { "HintFind", "Find", "Поиск" },
            { "HintKinds", "Markers", "Маркеры" },
            { "FindPlace", "Find a place", "Найти место" },
            { "FoundNone", "Nothing found", "Ничего не найдено" },
            { "AllKinds", "All markers", "Все маркеры" },
            { "KindTip", "Click: show or hide.  Right click: only these", "Левая кнопка: показать или скрыть.  Правая: только их" },
            { "TabGeneral", "General", "Основное" },
            { "TabLook", "Picture", "Картинка" },
            { "Enabled", "Detailed world map on the map key", "Подробная карта мира на клавише карты" },
            { "EnabledTip", "Off: the map key opens the game's own map, as without this mod.", "Выключено: клавиша карты открывает обычную карту игры, как без этого мода." },
            { "SecWorld", "Building the map", "Построение карты" },
            { "StateNone", "Not built yet", "Ещё не построена" },
            { "StateReady", "Built", "Построена" },
            { "StateWaiting", "Waiting", "Ожидание" },
            { "Rebuild", "Rebuild the map", "Перегенерировать карту" },
            { "RebuildTip", "The map is made of your own game's files. It is rebuilt by itself when your plugins or archives change; press this after changing loose meshes.", "Карта строится из файлов вашей игры. При смене плагинов или архивов она перестраивается сама; нажмите, если меняли отдельные модели (файлы meshes)." },
            { "FirstTime", "Until it is built, the map key opens the game's own map.", "Пока она не построена, клавиша карты открывает обычную карту игры." },
            { "KeepLoaded", "Keep the world in memory", "Держать мир в памяти" },
            { "KeepLoadedTip", "The map opens at once. Off: its video memory is given back when it is closed (about 300 MB, with the lands of many mods up to 1 GB), and it takes a second or two to open.", "Карта открывается сразу. Выключено: после закрытия освобождается видеопамять (около 300 МБ, с землями многих модов до 1 ГБ), а открытие занимает одну-две секунды." },
            { "ShowBar", "Progress bar while it is built", "Полоска готовности при построении" },
            { "IconSize", "Marker size", "Размер маркеров" },
            { "IconOpacity", "Marker opacity", "Непрозрачность маркеров" },
            { "SameSize", "Markers always the same size", "Маркеры всегда одного размера" },
            { "SameSizeTip", "On: they stay the same however far you zoom. Off: smaller when seen from far, larger from near.", "Включено: размер не меняется при любом масштабе. Выключено: издалека меньше, вблизи больше." },
            { "OtherLands", "How the worlds are shown", "Как показывать миры" },
            { "OtherLandsTip", "As in the game: only the world you are in, the ways to others are the arrow markers.\nAll on one map: Skyrim, Solstheim and the other lands side by side.\nOne at a time: opens on the world you are in, any other is chosen from a list (Q, or the title at the top). The search finds places in all of them.\nSeen when the map is opened next.", "Как в игре: только мир, где вы находитесь, а пути в другие показаны стрелками.\nВсе на одной карте: Скайрим, Солстейм и другие земли лежат рядом.\nПо одному: открывается мир, где вы находитесь, любой другой выбирается из списка (Q или название вверху). Поиск находит места во всех.\nВидно при следующем открытии карты." },
            { "LandsGame", "As in the game", "Как в игре" },
            { "LandsAll", "All on one map (takes more video memory)", "Все на одной карте (больше видеопамяти)" },
            { "LandsOne", "One at a time, with a list", "По одному, с выбором из списка" },
            { "BetweenWorlds", "Fast travel between worlds", "Перемещение между мирами" },
            { "BetweenWorldsTip", "From Skyrim to Solstheim and the other lands on the map, to the places already discovered. Off: only within the world you are in, as in the game.", "Из Скайрима на Солстейм и в другие земли на карте, к уже открытым местам. Выключено: только в пределах своего мира, как в игре." },
            { "OtherWorld", "It lies in another world: travel between worlds is off in the settings.", "Это в другом мире: перемещение между мирами выключено в настройках." },
            { "Names", "Names of towns", "Названия городов" },
            { "NamesTip", "The names of cities, towns and villages are always written; the others under the cursor.", "Названия городов и деревень написаны всегда, остальные видны под курсором." },
            { "Legend", "Strip of markers at the foot of the map", "Полоса маркеров внизу карты" },
            { "LegendTip", "Each kind of marker can be shown or hidden there with a click.", "На ней любой вид маркеров показывается и скрывается нажатием." },
            { "LegendLook", "Icons on the strip", "Значки на полосе" },
            { "LegendOpen", "As of discovered places", "Как у открытых мест" },
            { "LegendShut", "As of undiscovered places", "Как у неоткрытых мест" },
            { "Heard", "Places not discovered yet", "Ещё не открытые места" },
            { "HeardTip", "The places marked on your map that you have not been to yet.", "Места, отмеченные на вашей карте, где вы ещё не были." },
            { "Unknown", "Places you know nothing of", "Места, о которых вы ещё не знаете" },
            { "UnknownTip", "The game hides the places of Solstheim and the other lands until you get there. They are shown grey, as the ones not discovered yet; no fast travel to them.", "Игра прячет места Солстейма и других земель, пока вы туда не попадёте. Они показаны серым, как неоткрытые; переместиться к ним нельзя." },
            { "UnknownNone", "Hide", "Не показывать" },
            { "UnknownChief", "Chief places of the other lands", "Главные места других земель" },
            { "UnknownLands", "All places of the other lands", "Все места других земель" },
            { "UnknownAll", "All places, Skyrim's too", "Все места, и в Скайриме" },
            { "Quests", "Quest targets", "Цели заданий" },
            { "HereSize", "Size of the character's arrow", "Размер стрелки персонажа" },
            { "Remember", "Remember zoom and tilt", "Запоминать масштаб и наклон" },
            { "Place", "Open where it was closed", "Открывать там, где закрыли" },
            { "PlaceTip", "The same place, zoom, turn and world as when you closed the map. After a game is loaded, or once you have gone to another world, it opens on you again.", "То же место, масштаб, поворот и мир, что и при закрытии карты. После загрузки игры или перехода в другой мир карта снова откроется на вас." },
            { "StartTilt", "Tilt", "Наклон" },
            { "TurnSpeed", "Turning speed", "Скорость поворота" },
            { "InvertX", "Invert left and right", "Инверсия влево-вправо" },
            { "InvertY", "Invert up and down", "Инверсия вверх-вниз" },
            { "Language", "Language", "Язык" },
            { "Smooth", "Smooth edges", "Сглаживание" },
            { "SmoothTip", "4x MSAA and soft shadows. Off: less video memory and a lighter picture.", "4x MSAA и мягкие тени. Выключено: меньше видеопамяти, легче картинка." },
            { "Shadows", "Shadows", "Тени" },
            { "FollowSun", "Light by the time of day", "Свет по времени суток" },
            { "FollowSunTip", "The light follows the game's sun, moonlight at night. Off: always day.", "Свет идёт за солнцем игры, ночью лунный. Выключено: всегда день." },
            { "RoadsShown", "Show roads (navmesh)", "Показывать дороги (навмеши)" },
            { "RoadsShownTip", "The roads are drawn from the game's navmesh.", "Дороги рисуются по навмешам игры." },
            { "Roads", "Road width", "Ширина дорог" },
            { "Trees", "Trees", "Деревья" },
            { "Plants", "Bushes", "Кусты" },
            { "Water", "Water", "Вода" },
            { "SeaAround", "Sea round the lands", "Море вокруг земель" },
            { "SeaAroundTip", "Fills all that lies between the lands with one sea. Off: a plain dark ground there; the lands keep their own water.", "Заливает всё между землями одним морем. Если выключить, там будет просто тёмный фон, а у самих земель их вода останется." },
            { "Materials", "Materials told apart", "Различать материалы" },
            { "Debug", "Detailed log", "Подробный лог" },
            { "DebugTip", "A panel on the map: time, video memory. The same goes to SKSE/DetailedWorldMap.log.", "Окно на карте: время и видеопамять. То же пишется в SKSE/DetailedWorldMap.log." },
            { "Defaults", "Defaults of this page", "Сбросить этот раздел" },
            { "TabLands", "Worlds", "Миры" },
            { "LandsTip", "Ticked: the mod's lands lie on the common map. Unticked: they are taken off it and have a map of their own, shown only while you are there. Seen when the map is opened next.", "С галочкой: земли мода лежат на общей карте. Без галочки: на общей карте их нет, у них своя карта, и видна она, только пока вы там. Вступает в силу при следующем открытии карты." },
            { "LandsOff", "\"How the worlds are shown\" is set as in the game: only the land you are in is shown.", "Выбрано «Как в игре»: показывается только та земля, где вы находитесь." },
            { "LandsOwn", "Always maps of their own", "Всегда отдельной картой" },
            { "LandsOwnTip", "Realms without map markers: shown while you are in them.", "Миры без маркеров: видны, только пока вы в них." },
            { "LandsNone", "No mods with lands of their own were found.", "Модов со своими мирами не найдено." },
            { "HintLands", "Worlds", "Миры" },
            { "PickTitle", "Which mark to put here?", "Какую метку поставить?" },
            { "PickDestination", "Destination: the game's own, shown on the compass", "Цель пути: метка игры, видна на компасе" },
            { "OwnMark", "Your mark", "Ваша метка" },
            { "OwnMarkOf", "Your mark: {}", "Ваша метка: {}" },
            { "OwnMarkOff", "Delete this mark?", "Удалить эту метку?" },
            { "Delete", "Delete", "Удалить" },
            { "KeyLeft", "LMB", "ЛКМ" },
            { "KeyRight", "RMB", "ПКМ" },
            { "KeySpace", "Space", "Пробел" },
            { "TabMarkers", "Markers", "Маркеры" },
            { "TabView", "View and controls", "Вид и управление" },
            { "SecService", "Service", "Служебное" },
            { "SecSize", "Look of the markers", "Вид маркеров" },
            { "SecShown", "What is shown", "Что показывать" },
            { "SecOpening", "When the map opens", "При открытии карты" },
            { "SecControls", "Turning the map", "Поворот карты" },
            { "SecMods", "Worlds of mods", "Миры модов" },
            { "SecLight", "Light and shadows", "Свет и тени" },
            { "SecDrawn", "What is drawn", "Что рисовать" },
            { "SecQuality", "Quality", "Качество" },
            { "ResetAll", "Reset all settings", "Сбросить все настройки" },
            { "ResetSure", "Press again to reset everything", "Нажмите ещё раз, чтобы сбросить всё" },
            { "PinRed", "Red pin", "Красная метка" },
            { "PinOrange", "Orange pin", "Оранжевая метка" },
            { "PinYellow", "Yellow pin", "Жёлтая метка" },
            { "PinGreen", "Green pin", "Зелёная метка" },
            { "PinBlue", "Blue pin", "Синяя метка" },
            { "PinViolet", "Violet pin", "Фиолетовая метка" },
            { "SignCross", "Cross", "Крестик" },
            { "SignEnemy", "Enemy", "Враг" },
            { "SignLoot", "Loot", "Добыча" },
            { "SignNote", "Important", "Важное" },
            { "SignAsk", "To explore", "Исследовать" },
            { "SignStar", "Favourite place", "Избранное место" },
            { "SignFlag", "Flag", "Флажок" },
            { "SignHome", "Home", "Дом" },
            { "SignLock", "Locked", "Заперто" },
            { "SignCoin", "Trader", "Торговец" },
            { "SignLeaf", "Ingredients", "Ингредиенты" },
            { "Colours", "The textures' own colours", "Цвета самих текстур" },
            { "ColoursTip", "How much of the real colours of the game's textures (and of your texture mods) the land and what stands on it take. 0: everything in one sepia.", "Насколько земля и всё, что на ней стоит, берёт настоящие цвета текстур игры (и ваших модов на текстуры). 0: всё в одной сепии." },
            { "Moods", "Worlds in a light of their own", "Настроение миров" },
            { "MoodsTip", "The Soul Cairn violet and dark, Apocrypha green, the Deadlands red, as their weather has them.", "Каирн душ фиолетовый и тёмный, Апокриф зелёный, Мёртвые земли красные, как в игре их делает погода." },
            { "Strike", "Cross out cleared places", "Зачёркивать зачищенные места" },
            { "StrikeTip", "Point at a marker and press X (the middle mouse button; on a gamepad press the left stick) to cross it out or to take the line off again. Your own choice stays with the save, whatever this setting.", "Наведите на маркер и нажмите X (или среднюю кнопку мыши, на геймпаде нажмите левый стик), чтобы зачеркнуть его или снять зачёркивание. Ваш выбор хранится в сохранении и от этой настройки не зависит." },
            { "HintStrike", "Cross out", "Зачеркнуть" },
            { "Struck", "Crossed out by you", "Зачёркнуто вами" },
            { "Weather", "Weather over the map", "Погода над картой" },
            { "WeatherTip", "Clouds with their shadows, mist in the hollows, rain and snow. Round your character it is the game's own weather, elsewhere it is calm.", "Облака с тенями, туман в низинах, дождь и снег. Вокруг персонажа погода такая же, как в игре, в остальных местах спокойная." },
            { "WeatherMuch", "How visible", "Заметность" },
            { "Clouds", "Clouds", "Облака" },
            { "Mist", "Mist", "Туман" },
            { "Rain", "Rain and snow", "Дождь и снег" },
            { "WaterTint", "The water's colour", "Оттенок воды" },
            { "TintNone", "As drawn", "Как нарисована" },
            { "TintBlue", "Deep blue", "Тёмно-синяя" },
            { "TintSky", "Light blue", "Голубая" },
            { "TintTurquoise", "Turquoise", "Бирюзовая" },
            { "TintGreen", "Green", "Зелёная" },
            { "TintSteel", "Steel grey", "Серо-стальная" },
            { "TintInk", "Ink black", "Чернильная" },
            { "TintOwn", "Your own", "Свой цвет" },
            { "WaterTintTip", "The rivers, the lakes and the sea round the lands. Worlds in a light of their own tint it further.", "Реки, озёра и море вокруг земель. В мирах со своим настроением вода окрашивается ещё и им." },
        };
        static_assert(std::size(kTexts) == static_cast<std::size_t>(S::kTotal));

        constexpr const char* kCodes[kLanguages]{ "", "en", "ru", "fr", "it", "de", "es", "pl", "zh", "ja" };

        struct Language
        {
            std::array<std::string, std::size(kTexts)>   texts;
            std::unordered_map<std::string, std::string> kinds;  // by the English name
        };

        const std::array<Language, kLanguages>& All()  // read once
        {
            static const auto all = [] {
                std::array<Language, kLanguages> out;
                for (int i = kEn; i < kLanguages; ++i) {
                    auto& to = out[static_cast<std::size_t>(i)];
                    for (std::size_t t = 0; t < std::size(kTexts); ++t) to.texts[t] = i == kRu ? kTexts[t].ru : i == kEn ? kTexts[t].en : out[kEn].texts[t];
                    std::ifstream file(std::filesystem::path("Data/SKSE/Plugins/DetailedWorldMap/Translations") / std::format("{}.txt", kCodes[i]), std::ios::binary);
                    if (!file) {
                        if (i > kRu) logger::warn("translations: {}.txt not found", kCodes[i]);
                        continue;
                    }
                    std::unordered_map<std::string, std::string> read;
                    for (std::string line; std::getline(file, line);) {
                        if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
                        const auto eq = line.find('=');
                        if (line.empty() || line[0] == ';' || eq == std::string::npos) continue;
                        const auto trim = [](std::string_view s) {
                            const auto a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
                            return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
                        };
                        const auto key = trim(std::string_view(line).substr(0, eq));
                        auto       text = trim(std::string_view(line).substr(eq + 1));
                        for (std::size_t at = 0; (at = text.find("\\n", at)) != std::string::npos; ++at) text.replace(at, 2, "\n");
                        if (text.empty()) continue;
                        if (key.starts_with("Kind.")) to.kinds[key.substr(5)] = std::move(text);
                        else read[key] = std::move(text);
                    }
                    for (std::size_t t = 0; t < std::size(kTexts); ++t) {
                        const auto it = read.find(kTexts[t].key);
                        if (it == read.end()) continue;
                        // a place for a name lost or broken in a translation would throw when it is written
                        const auto places = [](std::string_view s) { return std::pair(std::ranges::count(s, '{'), std::ranges::count(s, '}')); };
                        const std::string_view en = kTexts[t].en;
                        if (places(it->second) == places(en) && (en.find("{}") == en.npos) == (it->second.find("{}") == std::string::npos)) to.texts[t] = it->second;
                        else logger::warn("translations: {}.txt: {} must have {{}} as in English", kCodes[i], kTexts[t].key);
                    }
                }
                return out;
            }();
            return all;
        }

        Id Game()
        {
            static const Id game = [] {
                constexpr std::pair<const char*, Id> kNames[]{ { "RUSSIAN", kRu }, { "FRENCH", kFr }, { "ITALIAN", kIt }, { "GERMAN", kDe }, { "SPANISH", kEs }, { "POLISH", kPl }, { "CHINESE", kZh }, { "JAPANESE", kJa } };
                const auto ini = RE::INISettingCollection::GetSingleton();
                const auto s = ini ? ini->GetSetting("sLanguage:General") : nullptr;
                if (s && s->GetType() == RE::Setting::Type::kString && s->GetString()) for (const auto& [name, id] : kNames) if (_stricmp(s->GetString(), name) == 0) return id;
                return kEn;
            }();
            return game;
        }
    }

    Id Current()
    {
        const int set = Settings::Get().language;
        return set > kGame && set < kLanguages ? static_cast<Id>(set) : Game();
    }

    const char* T(S a_text) { return All()[Current()].texts[static_cast<std::size_t>(a_text)].c_str(); }

    const char* Kind(const char* a_en, const char* a_ru)
    {
        const auto  now = Current();
        const auto& kinds = All()[now].kinds;
        const auto  it = kinds.find(a_en);
        return it != kinds.end() ? it->second.c_str() : now == kRu ? a_ru : a_en;
    }

    std::string L(S a_text) { return std::format("{}###w{}", T(a_text), static_cast<int>(a_text)); }
}
