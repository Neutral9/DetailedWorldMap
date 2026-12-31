#include "Notes.h"

namespace Notes
{
    namespace
    {
        constexpr std::uint32_t kPlugin = 'DWMp', kRecord = 'NOTE', kVersion = 2, kCrossed = 'CROS';
        constexpr std::size_t   kMost = 2000;

        std::mutex        lock;  // of the two below
        std::vector<Note> notes;
        std::uint32_t     last = 0;
        std::unordered_map<RE::FormID, bool> crossed;  // under lock too

        struct Written
        {
            RE::FormID   world;
            float        x, y, z;
            std::int32_t kind;
        };
        static_assert(sizeof(Written) == 20);

        void Save(SKSE::SerializationInterface* a_to)
        {
            std::vector<Written> all;
            {
                std::scoped_lock guard(lock);
                for (const auto& n : notes) all.push_back({ n.world, n.at.x, n.at.y, n.at.z, n.kind });
            }
            const auto count = static_cast<std::uint32_t>(all.size());
            if (!a_to->OpenRecord(kRecord, kVersion) || !a_to->WriteRecordData(&count, sizeof(count)) || (count && !a_to->WriteRecordData(all.data(), count * static_cast<std::uint32_t>(sizeof(Written))))) logger::error("notes: not saved");
            std::vector<std::uint32_t> marks;  // a marker, crossed out or not
            {
                std::scoped_lock guard(lock);
                for (const auto& [id, on] : crossed) marks.push_back(id), marks.push_back(on);
            }
            const auto pairs = static_cast<std::uint32_t>(marks.size() / 2);
            if (pairs && (!a_to->OpenRecord(kCrossed, 1) || !a_to->WriteRecordData(&pairs, sizeof(pairs)) || !a_to->WriteRecordData(marks.data(), pairs * 8))) logger::error("notes: what is crossed out was not saved");
        }

        void Load(SKSE::SerializationInterface* a_from)
        {
            std::vector<Note> read;
            std::unordered_map<RE::FormID, bool> marks;
            std::uint32_t     type = 0, version = 0, length = 0;
            while (a_from->GetNextRecordInfo(type, version, length)) {
                std::uint32_t count = 0;
                if (type == kCrossed && version == 1 && a_from->ReadRecordData(&count, sizeof(count)) == sizeof(count)) {
                    for (std::uint32_t i = 0, w[2]{}; i < std::min<std::uint32_t>(count, 20000) && a_from->ReadRecordData(w, sizeof(w)) == sizeof(w); ++i)
                        if (RE::FormID now = 0; a_from->ResolveFormID(w[0], now)) marks[now] = w[1] != 0;
                    continue;
                }
                if (type != kRecord || version < 1 || version > kVersion || a_from->ReadRecordData(&count, sizeof(count)) != sizeof(count)) continue;
                for (std::uint32_t i = 0; i < std::min<std::uint32_t>(count, kMost); ++i) {
                    Written w{};
                    if (a_from->ReadRecordData(&w, sizeof(w)) != sizeof(w)) break;
                    RE::FormID now = 0;
                    if (!a_from->ResolveFormID(w.world, now) || !std::isfinite(w.x) || !std::isfinite(w.y) || !std::isfinite(w.z)) continue;  // (its mod is gone)
                    if (version == 1 && w.kind >= 100) w.kind += kPins - 100;  // (the pins were counted from there)
                    read.push_back({ 0, now, { w.x, w.y, w.z }, w.kind });
                }
            }
            std::scoped_lock guard(lock);
            notes = std::move(read), crossed = std::move(marks);
            for (auto& n : notes) n.id = ++last;
        }

        void Revert(SKSE::SerializationInterface*)  // another game begins
        {
            std::scoped_lock guard(lock);
            notes.clear(), crossed.clear();
        }
    }

    void Register()
    {
        const auto to = SKSE::GetSerializationInterface();
        if (!to) return;
        to->SetUniqueID(kPlugin);
        to->SetSaveCallback(Save);
        to->SetLoadCallback(Load);
        to->SetRevertCallback(Revert);
    }

    std::vector<Note> All()
    {
        std::scoped_lock guard(lock);
        return notes;
    }

    void Add(RE::FormID a_world, const RE::NiPoint3& a_at, int a_kind)
    {
        std::scoped_lock guard(lock);
        if (notes.size() < kMost) notes.push_back({ ++last, a_world, a_at, a_kind });
    }

    void Remove(std::uint32_t a_id)
    {
        std::scoped_lock guard(lock);
        std::erase_if(notes, [&](const Note& n) { return n.id == a_id; });
    }

    std::unordered_map<RE::FormID, bool> Crossed()
    {
        std::scoped_lock guard(lock);
        return crossed;
    }

    void Cross(RE::FormID a_marker, std::optional<bool> a_on)
    {
        std::scoped_lock guard(lock);
        if (a_on) crossed[a_marker] = *a_on; else crossed.erase(a_marker);
    }
}
