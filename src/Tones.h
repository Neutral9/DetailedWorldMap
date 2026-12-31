#pragma once

#include "GameFiles.h"

#include <mutex>

// The colour a texture has as a whole: the mean of one of its small pictures (the last in the file), what is see-through left out.
namespace Tones
{
    struct Tone
    {
        float r = 0.0f, g = 0.0f, b = 0.0f;  // 0 .. 1, as the file has them
        bool  there = false;
    };

    // out of the last bytes of a .dds and its first 148. None: a form not known here
    Tone Mean(const GameFiles::Bytes& a_head, const GameFiles::Bytes& a_tail);

    // 5, 6 and 5 bits; 0: none
    std::uint16_t Pack(const Tone& a_tone);

    class Book  // many threads at once
    {
    public:
        explicit Book(const GameFiles::Meshes& a_files) : files(a_files) {}
        Tone        Of(const std::string& a_texture);  // as a model or a texture set names it, in lower case
        std::size_t Count() const { return known.size(); }

    private:
        const GameFiles::Meshes&              files;
        std::mutex                            lock;
        std::unordered_map<std::string, Tone> known;
    };
}
