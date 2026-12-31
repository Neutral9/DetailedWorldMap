#pragma once

// the player's own marks on the map: as many as they like, each with a picture of their choice. Kept in the save (SKSE's own
// file beside it), in the numbers of the world they lie in
namespace Notes
{
    inline constexpr int kPins = 1000, kPlain = 6, kColours = 17;  // from there on pins: six plain ones in a colour, then those with a sign; below: a picture out of Kinds::kAll

    struct Note
    {
        std::uint32_t id = 0;  // while the game runs
        RE::FormID    world = 0;
        RE::NiPoint3  at;
        int           kind = kPins;
    };

    void              Register();  // while the plugin loads
    std::vector<Note> All();
    void              Add(RE::FormID a_world, const RE::NiPoint3& a_at, int a_kind);
    void              Remove(std::uint32_t a_id);

    // markers of the game the player has crossed out, or taken the line off (by their references)
    std::unordered_map<RE::FormID, bool> Crossed();
    void                                 Cross(RE::FormID a_marker, std::optional<bool> a_on);  // none: as the game has it
}
