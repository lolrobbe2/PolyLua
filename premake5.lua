-- Auto-generate Catch2 user config so CMake isn't needed
os.mkdir("third_party/catch2_config/catch2")
io.writefile("third_party/catch2_config/catch2/catch_user_config.hpp", [[
#pragma once
#define CATCH_CONFIG_DEFAULT_REPORTER "console"
#define CATCH_CONFIG_CONSOLE_WIDTH 80
]])

workspace "PolyLua"
    configurations { "Debug", "Release" }
    architecture "x86_64"
    language "C++"
    cppdialect "C++20"
    startproject "PolyLuaHost50_Tests"

    targetdir ("bin/%{cfg.buildcfg}")
    objdir ("bin-int/%{cfg.buildcfg}/%{prj.name}")

    filter "configurations:Debug"
        symbols "On"
        optimize "Off"

    filter "configurations:Release"
        optimize "Speed"

    -- Silence Lua 5.0's legacy C89 `register` keyword warnings in C++20
    filter "toolset:gcc or clang"
        buildoptions { "-Wno-register" }
    filter "toolset:msc"
        buildoptions { "/wd5033" }
    filter {}

-- ============================================================================
-- Third-Party Dependencies
-- ============================================================================
group "ThirdParty"

project "AsmJit"
    kind "StaticLib"
    defines { "ASMJIT_STATIC" }
    includedirs { "third_party/asmjit" }
    files {
        "third_party/asmjit/asmjit/**.h",
        "third_party/asmjit/asmjit/**.cpp"
    }
    removefiles {
        "third_party/asmjit/asmjit/**_test.cpp"
    }
    filter "system:linux or macosx"
        links { "pthread", "rt" }
    filter {}


project "Catch2"
    kind "StaticLib"
    includedirs {
        "third_party/catch2/src",
        "third_party/catch2_config"
    }
    files {
        "third_party/catch2/src/catch2/**.hpp",
        "third_party/catch2/src/catch2/**.cpp"
    }

group ""

-- ============================================================================
-- Core Libraries & Version Hosts
-- ============================================================================

project "PolyLuaTranslator"
    kind "StaticLib"
    defines { "ASMJIT_STATIC" }
    includedirs {
        "translator",
        "core",
        "third_party/asmjit"
    }
    files {
        "translator/*.hpp",
        "translator/*.h",
        "translator/*.cpp"
    }
    links { "AsmJit" }

project "PolyLuaHost50"
    kind "StaticLib"
    compileas "C++"
    defines { "ASMJIT_STATIC" }

    includedirs {
        ".",
        "third_party"
    }

    files {
        "core/*.hpp",
        "core/*.h",
        "third_party/lua-5.0/include/*.h",
        "third_party/lua-5.0/src/*.h",
        "third_party/lua-5.0/src/lib/*.c",
        "adapters/lua50/*.h",
        "adapters/lua50/*.c",
        "adapters/lua50/*.cpp"
    }

    removefiles {
        "third_party/lua-5.0/src/lua/lua.c"
    }

    links { "PolyLuaTranslator", "AsmJit" }

    filter "system:linux or macosx"
        links { "m", "dl", "pthread" }
    filter {}

-- ============================================================================
-- Per-Project Catch2 Test Suites
-- ============================================================================
group "Tests"

project "PolyLuaTranslator_Tests"
    kind "ConsoleApp"
    defines { "ASMJIT_STATIC" }
    includedirs {
        "translator",
        "core",
        "third_party/asmjit",
        "third_party/catch2/src",
        "third_party/catch2_config"
    }
    files {
        "translator/tests/**.cpp"
    }
    links { "PolyLuaTranslator", "AsmJit", "Catch2" }

project "PolyLuaHost50_Tests"
    kind "ConsoleApp"
    defines { "ASMJIT_STATIC" }
    includedirs {
        "core",
        "translator",
        "third_party/catch2/src",
        "third_party/catch2_config"
    }
    files {
        "adapters/lua50/tests/**.cpp"
    }
    links { "PolyLuaHost50", "PolyLuaTranslator", "AsmJit", "Catch2" }

group ""
