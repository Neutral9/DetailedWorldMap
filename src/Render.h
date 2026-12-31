#pragma once

#include <string>

#include "Builder.h"

#include <filesystem>

struct ID3D11Device;
struct ID3D11DeviceContext;

// The world's picture. Seen straight from afar, it does not change when the view is moved: what there is of it is shifted, and only
// the strip that comes into sight is drawn. Turned or zoomed it is drawn anew each frame. Each thing is drawn by its size on the screen as one of World::kLods; what is
// on the screen is chosen on a thread of its own.
namespace Render
{
    struct View
    {
        float x = 0.0f, y = 0.0f, z = 0.0f;  // the point in the screen's middle
        float yaw = 0.0f, tilt = 1.0f;       // radians: 0 north up; over the ground
        float range = 10000.0f;              // world units from the middle to the screen's top
        float width = 0.0f, height = 0.0f;   // the screen, px

        float Scale() const { return height * 0.5f / range; }  // px a world unit
        void  ToScreen(float a_x, float a_y, float a_z, float& a_sx, float& a_sy) const;
        void  ToGround(float a_sx, float a_sy, float& a_x, float& a_y) const;  // the point at the height z under it
    };

    struct Look
    {
        float sun[3]{ -0.4511f, 0.5514f, 0.7018f };  // towards it
        float night = 0.0f;                          // 0 the sun's light .. 1 the moon's
        float shadows = 1.0f;                        // how dark (0: none)
        float roads = 1.0f;                          // 0: none; past 1 wider
        bool  sea = true;                            // poured round the lands; else a plain dark ground
        float colours = 1.0f;                        // how much of the textures' own there is (0: one sepia)
        bool  moods = true;                          // some worlds in a light of their own
        float tint[4]{};                             // the water's colour, how much of it (0: as it is drawn)
        bool  water = true, trees = true, plants = true, materials = true, smooth = true;
        bool  operator==(const Look&) const = default;
    };

    struct Weather  // over the picture, each 0 .. 1; it moves while the picture under it stays as it is
    {
        bool  on = false;
        float much = 1.0f;                           // how clearly there is any of it
        float clouds = 0.0f, mist = 0.0f, rain = 0.0f, snow = 0.0f;  // round the character
        float calmClouds = 0.0f, calmMist = 0.0f;    // everywhere else
        bool  here = false;                          // the character is on this map, at
        float x = 0.0f, y = 0.0f;
        float wind = 0.3f;
    };

    struct Stats
    {
        float gpuMs = 0.0f, cpuMs = 0.0f;  // of the last picture drawn (the GPU's: of one a few frames ago)
        int   pictures = 0;                // drawn since the start
        std::size_t triangles = 0, calls = 0;  // the last picture's
        int   wholes = 0, strips = 0;             // since Recount: pictures drawn whole; moved, but for a strip
        int   why[6]{};                           // ...whole, as it was: the first or another world, turned, zoomed, otherwise lit or set, not by whole pixels or far, made finer at rest
        float wholeMost = 0.0f, stripMost = 0.0f;  // the GPU's worst of each, ms
        float waitMs = 0.0f, chooseMs = 0.0f, chooseSunMs = 0.0f;  // the last picture's wait for what is to be drawn; what choosing it took, and what throws shadows
        bool  fine = false;                // there is a picture
    };
    struct Holds  // what the world shown takes, bytes
    {
        std::size_t models = 0, land = 0, screens = 0;  // on the GPU: its models, its land, the pictures and shadows
        std::size_t ahead = 0;                          // ...another world read already
        std::size_t files = 0, own = 0;                 // its files, the game's memory
        std::size_t kinds = 0, shared = 0, things = 0, lands = 0;  // models, those of them another land has brought, what stands, lands
        std::size_t game = 0, room = 0;                 // the whole game's video memory, as much as Windows lets it have (0: not known)
    };

    void Prepare();                                  // the shaders, on a thread of their own
    // any thread but the render thread: a world read and handed to the GPU; its id is what Ready says then
    struct Part
    {
        std::filesystem::path      folder;
        std::vector<Builder::Piece> pieces;
        int                        only = -1;  // of these that one alone
    };
    bool Load(ID3D11Device* a_device, const std::vector<Part>& a_parts, std::uint32_t a_id, bool a_beside = false);  // the parts lie side by side
    bool  Take(std::uint32_t a_id);  // the one read beside the world shown takes its place, if it is this one
    void  Drop();                     // it is not wanted
    std::uint32_t Ready();                           // the world there is (0: none)
    void          Unload();
    bool          Box(float (&a_box)[4]);            // its cells: x0 y0 x1 y1
    float         Ground(float a_x, float a_y);      // the land's height, coarsely
    float Stand(float a_x, float a_y, float a_z);  // where a marker given this height stands: out of the air down onto what lies there, out of the ground up

    // render thread, every frame the map is up. a_goal: the view it is on its way to (zooming, turning); a_vx, a_vy: how fast it
    // moves (units a second). The picture, as large as the screen (ID3D11ShaderResourceView); nullptr: nothing yet
    void* Frame(ID3D11Device* a_device, ID3D11DeviceContext* a_context, const View& a_now, const View& a_goal, float a_vx, float a_vy, const Look& a_look, const Weather& a_weather = {});
    void  Whole(const View& a_view, float a_x, float a_y, float a_z, float& a_dx, float& a_dy);  // px from a point's place on the screen to a whole pixel, in a view that Snap was at
    void  Snap(View& a_view);                        // moved onto whole pixels of a net that lies still on the world: shifted, all of it looks as it did
    void  Rest(bool a_all);                          // the map closed: the pictures' memory given back (a_all) or kept
    Stats Told();
    void  Recount();
    std::string Spent();  // since then, for the log
    Holds Held(ID3D11Device* a_device = nullptr);
}
