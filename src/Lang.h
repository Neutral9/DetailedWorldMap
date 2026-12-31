#pragma once

// The mod's texts in nine languages, by the game's own language (or as set). English and Russian are in the plugin; all of
// them, those two as well, can be changed in Data/SKSE/Plugins/DetailedWorldMap/Translations/<code>.txt ("Key = text",
// "Kind.<English name> = text" for the kinds of markers). What a file lacks is English
namespace Lang
{
    enum class S
    {
        Building, Built, BuildFailed, Undiscovered, Cleared, Travel, Yes, No, MarkOff, MarkOffYes, Destination,
        CannotTravel, HintMove, HintZoom, HintTurn, HintReset, HintClick, HintPlayer, HintClose, HintLocal, HintSelect, HintFind, HintKinds,
        FindPlace, FoundNone, AllKinds, KindTip, TabGeneral, TabLook, Enabled, EnabledTip, SecWorld, StateNone, StateReady, StateWaiting,
        Rebuild, RebuildTip, FirstTime, KeepLoaded, KeepLoadedTip, ShowBar, IconSize, IconOpacity, SameSize, SameSizeTip, OtherLands, OtherLandsTip,
        LandsGame, LandsAll, LandsOne, BetweenWorlds, BetweenWorldsTip, OtherWorld, Names, NamesTip, Legend, LegendTip, LegendLook, LegendOpen, LegendShut, Heard, HeardTip,
        Unknown, UnknownTip, UnknownNone, UnknownChief, UnknownLands, UnknownAll, Quests, HereSize, Remember, Place, PlaceTip, StartTilt, TurnSpeed, InvertX,
        InvertY, Language, Smooth, SmoothTip, Shadows, FollowSun, FollowSunTip, RoadsShown, RoadsShownTip, Roads, Trees,
        Plants, Water, SeaAround, SeaAroundTip, Materials, Debug, DebugTip, Defaults, TabLands, LandsTip, LandsOff, LandsOwn,
        LandsOwnTip, LandsNone, HintLands, PickTitle, PickDestination, OwnMark, OwnMarkOf, OwnMarkOff, Delete, KeyLeft, KeyRight, KeySpace,
        TabMarkers, TabView, SecService, SecSize, SecShown, SecOpening, SecControls, SecMods, SecLight, SecDrawn, SecQuality, ResetAll,
        ResetSure, PinRed, PinOrange, PinYellow, PinGreen, PinBlue, PinViolet, SignCross, SignEnemy, SignLoot, SignNote, SignAsk,
        SignStar, SignFlag, SignHome, SignLock, SignCoin, SignLeaf,
        Colours, ColoursTip, Moods, MoodsTip, Strike, StrikeTip, HintStrike, Struck,
        Weather, WeatherTip, WeatherMuch, Clouds, Mist, Rain,
        WaterTint, TintNone, TintBlue, TintSky, TintTurquoise, TintGreen, TintSteel, TintInk, TintOwn, WaterTintTip,
        kTotal
    };
    // the setting's values, 0: as the game
    enum Id { kGame, kEn, kRu, kFr, kIt, kDe, kEs, kPl, kZh, kJa, kLanguages };

    Id          Current();
    const char* T(S a_text);
    const char* Kind(const char* a_en, const char* a_ru);  // a kind of markers
    std::string L(S a_text);  // with an id of its own for the menu
}
