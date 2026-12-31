#pragma once

#include "GameFiles.h"

#include <map>

// Models read out of the game's .nif files, and made simpler.
namespace Shapes
{
    using namespace GameFiles;

    // a transform: turned, scaled, moved
    struct X { float r[9]{ 1, 0, 0, 0, 1, 0, 0, 0, 1 }, t[3]{}, s = 1; };
    X operator*(const X& a, const X& b);

    struct Mesh { std::vector<float> v; std::vector<u32> i; };

    // a shape of a model. leaf: 1 its picture is of leaves, 2 it grows, 4 it hangs; tint: its material, of leaves (material << 4 | tint)
    struct Part { std::string tex; std::vector<float> v; std::vector<u32> i; int kind = 0, tint = 0, leaf = 0; float radius = 0, c[3]{}; bool kept = false; };
    struct Model { std::string path; std::map<std::string, std::string> swaps; std::vector<Part> parts; float whole = 0; };

    bool Has(const std::string& a_text, std::initializer_list<const char*> a_words);
    void Read(Model& a_model, const Bytes& a_nif);  // its parts

    Mesh Weld(const std::vector<float>& a_points, const std::vector<u32>& a_corners);  // points in one place made one
    Mesh Coarse(const Mesh& a_mesh, float a_cell, bool a_thin);                         // what lies in a square of a side of a_cell made one point; a_thin: a floe keeps its top
    Mesh Far(const Mesh& a_crown);                                                      // a crown (Foliage::Hull) far off

    struct Look { double top = 0, side = 0; };
    Look LookOf(const Mesh& a_mesh);  // how much of it there is to see from above, from a side
}
