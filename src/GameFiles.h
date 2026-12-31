#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// The game's files as they lie on the disk: plugins' packed records, archives, loose files.
namespace GameFiles
{
    using u8 = std::uint8_t; using u16 = std::uint16_t; using u32 = std::uint32_t; using u64 = std::uint64_t; using i32 = std::int32_t; using i64 = std::int64_t;
    using Bytes = std::vector<u8>;

    std::string Low(std::string a_path);  // lower case, backslashes

    // unpacks a compressed record (zlib). False: broken
    bool Inflate(const std::uint8_t* a_in, std::size_t a_size, std::vector<std::uint8_t>& a_out, std::size_t a_length);

    // a file seen as memory, never written
    class Mapped
    {
    public:
        explicit Mapped(const std::filesystem::path& a_path);
        ~Mapped();
        Mapped(const Mapped&) = delete;
        Mapped& operator=(const Mapped&) = delete;

        const u8*   data = nullptr;
        std::size_t size = 0;

    private:
        void* file = nullptr;
        void* map = nullptr;
    };

    // the meshes of the archives and the loose ones over them; read by many threads at once
    class Meshes
    {
    public:
        Meshes(const std::vector<std::filesystem::path>& a_archives, std::filesystem::path a_data);
        bool        Load(const std::string& a_model, Bytes& a_out) const;  // a_model: as a plugin names it, in lower case
        bool        Read(const std::string& a_file, Bytes& a_out) const;   // any file of the archives, by its whole path
        bool        Ends(const std::string& a_file, std::size_t a_first, std::size_t a_last, Bytes& a_head, Bytes& a_tail) const;  // the first and last bytes of any file, loose or not
        std::size_t Count() const { return files.size(); }

    private:
        struct Entry
        {
            u32 archive, size, at, flags;
        };
        std::vector<std::unique_ptr<Mapped>>   archives;
        std::unordered_map<std::string, Entry> files;
        std::filesystem::path                  data;
        void                                   Open(const std::filesystem::path& a_path);
    };
}
