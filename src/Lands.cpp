#include "Lands.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

namespace Lands
{
    namespace
    {
        std::string Cut(const std::string& a_text)
        {
            const auto first = a_text.find_first_not_of(" \t\r");
            return first == std::string::npos ? "" : a_text.substr(first, a_text.find_last_not_of(" \t\r") - first + 1);
        }

        std::vector<int> Numbers(std::string a_text)
        {
            std::ranges::replace(a_text, ',', ' ');
            std::istringstream in(a_text);
            std::vector<int>   out;
            for (int v; in >> v;) out.push_back(v);
            return out;
        }
    }

    std::vector<Land> Read(const std::filesystem::path& a_folder, const std::function<void(const std::string&)>& a_tell)
    {
        std::vector<Land>                  out;
        std::vector<std::filesystem::path> files;
        std::error_code                    ec;
        for (const auto& e : std::filesystem::directory_iterator(a_folder, ec)) if (e.path().extension() == ".ini") files.push_back(e.path());
        std::ranges::sort(files);
        for (const auto& path : files) {
            std::ifstream    file(path);
            if (!file) a_tell(std::format("{} could not be read", path.filename().string()));
            std::string      line, section;
            Land             land;
            std::vector<int> cells, at;
            const auto       done = [&] {
                if (section.empty()) return;
                auto& p = land.piece;
                const auto bad = [&](const char* a_why) { a_tell(std::format("{} [{}]: {}", path.filename().string(), section, a_why)); };
                if (p.plugin.empty() || !p.form) return bad("no Plugin or World");
                if (cells.size() != 4 || cells[2] < cells[0] || cells[3] < cells[1] || cells[2] - cells[0] > 300 || cells[3] - cells[1] > 300 || std::ranges::any_of(cells, [](int v) { return std::abs(v) > 900; })) return bad("Cells: four numbers are needed, west, south, east, north");
                p.x0 = cells[0], p.y0 = cells[1], p.x1 = cells[2], p.y1 = cells[3];
                land.mod = path.stem().string();
                land.alone = at.size() != 2;
                if (!land.alone) p.dx = std::clamp(at[0], -1000, 1000) - p.x0, p.dy = std::clamp(at[1], -1000, 1000) - p.y0;
                // its corners rounded, its rim gone into the sea, by how large it is
                const float least = static_cast<float>(std::min(p.x1 - p.x0, p.y1 - p.y0) + 1);
                if (p.round < 0.0f) p.round = std::clamp(least * 0.26f, 1.5f, 12.0f);
                if (p.fade < 0.0f) p.fade = std::clamp(least * 0.11f, 1.0f, 3.5f);
                out.push_back(land);
            };
            const auto fresh = [&](std::string a_section) {
                done();
                section = std::move(a_section);
                land = {}, cells.clear(), at.clear();
                land.piece = { "", 0, 0, 0, 0, 0, 0, 0, std::nanf(""), 1, true, true, -1000, 0, -1.0f, -1.0f };
            };
            while (std::getline(file, line)) {
                if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
                line = Cut(line);
                if (line.empty() || line[0] == ';' || line[0] == '#') continue;
                if (line[0] == '[') { fresh(line.substr(1, line.find(']') - 1)); continue; }
                const auto is = line.find('=');
                if (is == std::string::npos || section.empty()) continue;
                const auto key = Cut(line.substr(0, is));
                const auto value = Cut(line.substr(is + 1, line.find(" ;", is) == std::string::npos ? std::string::npos : line.find(" ;", is) - is - 1));
                auto&      p = land.piece;
                try {
                    if (key == "Plugin") p.plugin = value;
                    else if (key == "World") p.form = static_cast<std::uint32_t>(std::stoul(value, nullptr, 16)) & 0xFFFFFF;
                    else if (key == "Name") land.name = value;
                    else if (key == "NameRu") land.ru = value;
                    else if (key == "Cells") cells = Numbers(value);
                    else if (key == "At") at = Numbers(value);
                    else if (key == "With") land.with = value;
                    else if (key == "Mood") {  // a colour, how much of it
                        std::istringstream in(value);
                        std::string        colour;
                        float              much = 0.7f;
                        in >> colour >> much;
                        std::erase(colour, ','), std::erase(colour, '#');
                        const auto rgb = std::stoul(colour, nullptr, 16);
                        for (int i = 0; i < 3; ++i) p.mood[i] = static_cast<float>(rgb >> (16 - 8 * i) & 255) / 255.0f;
                        p.mood[3] = std::isfinite(much) ? std::clamp(much, 0.0f, 1.0f) : 0.7f;
                    }
                    else if (key == "Small") land.minor = value != "0";
                    else if (key == "Sea") p.sea = value != "0";
                    else if (key == "Floor") p.floor = value != "0";
                    else if (key == "Rough") p.rough = value != "0";
                    else if (key == "Up") p.dz = std::stof(value);
                    else if (key == "Round") p.round = std::clamp(std::stof(value), 0.0f, 40.0f);
                    else if (key == "Fade") p.fade = std::clamp(std::stof(value), 0.2f, 20.0f);
                } catch (const std::exception&) {
                    a_tell(std::format("{} [{}]: {} is not understood", path.filename().string(), section, line));
                }
            }
            done();
        }
        return out;
    }
}
