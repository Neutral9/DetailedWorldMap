-- CommonLibSSE-NG: the lib/commonlibsse-ng submodule (git submodule update --init --recursive)
includes("lib/commonlibsse-ng")

set_project("DetailedWorldMap")
set_version("1.0.0")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")
set_encodings("utf-8")

add_rules("mode.debug", "mode.releasedbg")

target("DetailedWorldMap")
    add_rules("commonlibsse-ng.plugin", {
        name = "DetailedWorldMap",
        author = "Neutral9",
        description = "Detailed 3D world map built from the game's own files."
    })

    add_files("src/**.cpp")
    add_headerfiles("src/**.h")
    -- extern: SKSEMenuFramework.h
    add_includedirs("src", "extern")
    set_pcxxheader("src/pch.h")
    add_defines("NOMINMAX")
    add_syslinks("gdi32", "cabinet")  -- the letters (Fonts.cpp); the world packed (Builder.cpp, World.cpp)
    -- CommonLib headers: nameless structs, zero-sized arrays, macro redefinitions
    add_cxxflags("cl::/wd4200", "cl::/wd4201", "cl::/wd4005")

    -- the default ini goes next to the dll; the menu saves into DetailedWorldMap_User.ini
    add_installfiles("dist/(SKSE/**)")
