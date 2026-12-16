local pkgconfig = require 'pkgconfig'
local addExternalIncludeDirs = externalincludedirs or sysincludedirs

local LIB_DIR = "lib/"
local IMGUI_DIR = path.join(LIB_DIR, "imgui")
local LINUX_DXC_DIR = path.join(LIB_DIR, "DirectXShaderCompiler/linux-x64")
local RUNTIME_DIR = "runtime/"
local SRC_DIR = "src/"
local BUILD_DIR = path.join("build", _ACTION or "none")

solution "ToyRaygun"
    startproject "ToyRaygun"
    location (BUILD_DIR)

    configurations { "Release", "Debug" }

    filter "system:windows"
        architecture "x86_64"

    filter "system:macosx"
        architecture "ARM64"
        systemversion "15.0"

    filter "configurations:Release*"
        defines { "NDEBUG" }
        optimize "Speed"
        symbols "On"

    filter "configurations:Debug*"
        defines { "_DEBUG" }
        optimize "Debug"
        symbols "On"

    filter {}
        
project "ToyRaygun"
    kind "ConsoleApp"
    language "C++"
    cppdialect "C++20"
    exceptionhandling "On"
    rtti "Off"
    warnings "Default"
    characterset "ASCII"
    location (BUILD_DIR)

    debugdir (RUNTIME_DIR)

    defines {
        "_THREAD_SAFE",
        "NOMINMAX"
    }

    addExternalIncludeDirs {
        path.join(LIB_DIR, "bx/include/"),
        path.join(LIB_DIR, "nlohmann_json/include/"),
        path.join(LIB_DIR, "tinyobjloader/include/"),
        path.join(IMGUI_DIR, "include"),
        path.join(IMGUI_DIR, "backends")
    }

    includedirs {
        SRC_DIR,
        path.join(LIB_DIR, "stb/include/")
    }

    -- Dear ImGui's core is prebuilt in lib/imgui/lib. Its backends are compiled here from source
    -- (copied from the same v1.93.1 tag) as they depend on SDL2 and each graphics API. The SDL2
    -- platform backend is shared, each rendering backend adds its own renderer backend below.
    files {
        path.join(SRC_DIR, "*.cpp"),
        path.join(SRC_DIR, "*.h"),
        path.join(SRC_DIR, "engine/*.cpp"),
        path.join(SRC_DIR, "engine/*.h"),
        path.join(RUNTIME_DIR, "shaders/**.h"),
        path.join(IMGUI_DIR, "backends/imgui_impl_sdl2.*")
    }

    filter "configurations:Debug*"
        defines {
            "BX_CONFIG_DEBUG=1",
        }

    filter "configurations:Release*"
        defines {
            "BX_CONFIG_DEBUG=0",
        }

    -- Rendering backends compiled into the build. More than one can be enabled per
    -- platform, the backend used is selected at runtime with --backend <name>.
    filter "system:windows"
        defines { "TOYRAYGUN_BACKEND_D3D12" }

    filter "system:macosx"
        defines { "TOYRAYGUN_BACKEND_METAL" }

    -- HLSL compiled with DXC, shared by the D3D12 (DXIL) and Vulkan (SPIR-V) backends.
    filter "system:windows or linux"
        files {
            path.join(SRC_DIR, "engine/DXC/**.cpp"),
            path.join(SRC_DIR, "engine/DXC/**.h")
        }

    -- Software raytracing, used by the D3D12 and Vulkan backends: a BVH built on the CPU by TinyBVH
    -- (vendored in lib/, header only) and traced in HLSL compute shaders.
    filter "system:windows or linux"
        addExternalIncludeDirs {
            path.join(LIB_DIR, "tinybvh/include/")
        }

        files {
            path.join(SRC_DIR, "engine/SoftwareRT/**.cpp"),
            path.join(SRC_DIR, "engine/SoftwareRT/**.h")
        }

    -- TinyBVH's SIMD builders need AVX2 and FMA (any x86-64 CPU since 2013-2015). Only the file
    -- that compiles TinyBVH targets them, the rest of the program keeps the default instruction set.
    filter { "system:windows", "files:**/SoftwareRT/CWBVH.cpp" }
        buildoptions { "/arch:AVX2" }

    filter { "system:linux", "files:**/SoftwareRT/CWBVH.cpp" }
        buildoptions { "-mavx2", "-mfma" }

    -- Vulkan: headers, volk (function loader) and VMA (memory allocator) are vendored in lib/.
    -- Vulkan functions are loaded at runtime by volk, so nothing links against the Vulkan loader.
    -- ImGui's Vulkan backend uses volk's function pointers too (IMGUI_IMPL_VULKAN_USE_VOLK).
    filter "system:windows or linux"
        defines { "TOYRAYGUN_BACKEND_VULKAN", "VK_NO_PROTOTYPES", "IMGUI_IMPL_VULKAN_USE_VOLK" }

        addExternalIncludeDirs {
            path.join(LIB_DIR, "Vulkan-Headers/include/"),
            path.join(LIB_DIR, "volk/"),
            path.join(LIB_DIR, "VulkanMemoryAllocator/include/")
        }

        files {
            path.join(SRC_DIR, "engine/Vulkan/**.cpp"),
            path.join(SRC_DIR, "engine/Vulkan/**.h"),
            path.join(LIB_DIR, "volk/volk.c"),
            path.join(IMGUI_DIR, "backends/imgui_impl_vulkan.*")
        }

    filter "action:vs*"
        buildoptions { "/Zc:__cplusplus", "/Zc:preprocessor" }

    filter "system:windows"
        staticruntime "On"

        includedirs {
            path.join(LIB_DIR, "SDL2-2.0.18/include/"),  
            path.join(LIB_DIR, "bx/include/compat/msvc/"),
            path.join(LIB_DIR, "DirectXShaderCompiler/inc/"),
            path.join(LIB_DIR, "DirectX/include/")  
        }

        files {
            path.join(SRC_DIR, "engine/D3D12/**.cpp"),
            path.join(SRC_DIR, "engine/D3D12/**.h"),
            path.join(RUNTIME_DIR, "shaders/hlsl/**.hlsl"),
            path.join(IMGUI_DIR, "backends/imgui_impl_dx12.*")
        }

        links { 
            "d3d12",
            "dxgi",
            "dxguid",
            "d3dcompiler",

            path.join(LIB_DIR, "SDL2-2.0.18/lib/x64/SDL2"),
            path.join(LIB_DIR, "DirectXShaderCompiler/lib/x64/dxcompiler")              
        }

        postbuildcommands {
            "{COPYFILE} \"" .. path.getabsolute(path.join(LIB_DIR, "SDL2-2.0.18/lib/x64/SDL2.dll")) .. "\" \"%{cfg.buildtarget.directory}/SDL2.dll\"",
            "{COPYFILE} \"" .. path.getabsolute(path.join(LIB_DIR, "DirectXShaderCompiler/bin/x64/dxcompiler.dll")) .. "\" \"%{cfg.buildtarget.directory}/dxcompiler.dll\"",
            "{COPYFILE} \"" .. path.getabsolute(path.join(LIB_DIR, "DirectXShaderCompiler/bin/x64/dxil.dll")) .. "\" \"%{cfg.buildtarget.directory}/dxil.dll\"",
        }

    filter { "system:windows", "configurations:Debug*" }
        links {
            path.join(LIB_DIR, "bx/lib/x64/bxDebug"),
            path.join(IMGUI_DIR, "lib/x64/imguiDebug")
        }

    filter { "system:windows", "configurations:Release*" }
        links {
            path.join(LIB_DIR, "bx/lib/x64/bxRelease"),
            path.join(IMGUI_DIR, "lib/x64/imguiRelease")
        }

    filter { "files:**.hlsl" }
        if excludefrombuild then
            excludefrombuild "On"
        else
            flags "ExcludeFromBuild"
        end

    filter "system:macosx"
        files {
            path.join(SRC_DIR, "engine/Metal/**.mm"),
            path.join(SRC_DIR, "engine/Metal/**.h"),
            path.join(RUNTIME_DIR, "shaders/metal/**.metal"),
            path.join(IMGUI_DIR, "backends/imgui_impl_metal.*")
        }

        libdirs { 
            path.join(LIB_DIR, "bx/lib/osx/"),
            path.join(IMGUI_DIR, "lib/osx")
        }

        links { 
            "bx%{cfg.buildcfg}",
            "imgui%{cfg.buildcfg}",

            "Foundation.framework",
            "Metal.framework",
            "MetalPerformanceShaders.framework",
            "QuartzCore.framework",     
        }

    -- Query SDL2 only on macOS hosts and apply it to the whole macOS target.
    if os.host() == "macosx" then
        pkgconfig.add_includes("sdl2")
        pkgconfig.add_links("sdl2")
    end

    -- The Metal renderer uses manual retain/release, but ImGui's Metal backend is written for ARC
    -- (it never releases what it allocates), so enable ARC for that one file.
    filter { "system:macosx", "files:**/imgui_impl_metal.mm" }
        buildoptions { "-fobjc-arc" }

    filter "system:linux"
        includedirs { "/usr/include/SDL2" }
        addExternalIncludeDirs {
            path.join(LINUX_DXC_DIR, "include/dxc")
        }

        libdirs {
            path.join(LIB_DIR, "bx/lib/linux-x64"),
            path.join(LINUX_DXC_DIR, "lib"),
            path.join(IMGUI_DIR, "lib/linux-x64")
        }
        links { "bx%{cfg.buildcfg}", "imgui%{cfg.buildcfg}", "SDL2", "dxcompiler", "dl" }

        runpathdirs { "%{cfg.buildtarget.directory}" }
        postbuildcommands {
            "{COPYFILE} \"" .. path.getabsolute(path.join(LINUX_DXC_DIR, "lib/libdxcompiler.so")) .. "\" \"%{cfg.buildtarget.directory}/libdxcompiler.so\"",
        }

    filter {}

    postbuildcommands {
        "{COPYDIR} \"" .. path.getabsolute(path.join(RUNTIME_DIR, "shaders")) .. "\" \"%{cfg.buildtarget.directory}\"",
        "{COPYDIR} \"" .. path.getabsolute(path.join(RUNTIME_DIR, "textures")) .. "\" \"%{cfg.buildtarget.directory}\"",
        "{COPYDIR} \"" .. path.getabsolute(path.join(RUNTIME_DIR, "scenes")) .. "\" \"%{cfg.buildtarget.directory}\"",
        "{COPYDIR} \"" .. path.getabsolute(path.join(RUNTIME_DIR, "meshes")) .. "\" \"%{cfg.buildtarget.directory}\""
    }
