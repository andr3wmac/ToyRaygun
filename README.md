![Toy Raygun Logo](img/logo.png?raw=true "Toy Raygun Logo")

# What is it?

A fun project to explore the differences between DirectX 12, Metal, and Vulkan raytracing APIs by abstracting them into a simple toy raytracer.

# Features

- DirectX12
- Metal
- Vulkan
- Windows, Linux, and OSX
- Runtime shader compilation
- Cornell Box scene
- SDL2 window and input
- Direct lighting with shadows
- Multi-bounce lighting
- Dear ImGui overlay (windowed only)
- JSON scenes with OBJ meshes and bindless textures
- Free-view camera (WASD + right mouse drag)
- Software raytracing (D3D12 and Vulkan) for GPUs without hardware raytracing: a wavefront path tracer in compute shaders, tracing a CWBVH built with TinyBVH. Renders the same image as hardware raytracing.
- Switching backend (D3D12 / Vulkan) and raytracing mode (hardware / software) at runtime from the overlay

# Usage

Run from the `runtime` folder:

```
ToyRaygun [--scene <file.json>] [--backend <name>] [--software-rt] [--output <file.png>] [--frames <count>]
```

- `--scene <file.json>`: scene file to load, defaults to `scenes/living_room.json`.
- `--backend <name>`: rendering backend to use (`d3d12`, `metal`, `vulkan`), defaults to the platform's native API.
- `--software-rt`: trace rays in compute shaders even if the GPU supports hardware raytracing. Without hardware support this is the fallback anyway.
- `--output <file.png>`: render headless (no window) and save the final frame as a PNG. 
- `--frames <count>`: number of frames to accumulate before exiting. Defaults to 256 with `--output`, otherwise runs until the window is closed.

# Dependencies

- [bx](https://github.com/bkaradzic/bx) as base library for math, etc.
- [SDL2](https://www.libsdl.org/) for windowing and input.
- [stb](https://github.com/nothings/stb) for image I/O.
- [JSON for Modern C++](https://github.com/nlohmann/json) (v3.12.0) for scene files.
- [tinyobjloader](https://github.com/tinyobjloader/tinyobjloader) (v2.0.1) for loading OBJ meshes.
- [Dear ImGui](https://github.com/ocornut/imgui) (v1.93.1) for the UI overlay. The core is prebuilt in `lib/imgui/lib`, the SDL2, DX12, Vulkan and Metal backends are compiled from `lib/imgui/backends`.
- [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler) (v1.9.2609) compiles the HLSL shaders to DXIL for D3D12 and SPIR-V for Vulkan.
- [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), [volk](https://github.com/zeux/volk) (vulkan-sdk-1.4.363.0) and [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) (v3.5.0) for Vulkan.
- [TinyBVH](https://github.com/jbikker/tinybvh) (v1.9.2) builds the BVH for software raytracing. Its CWBVH traversal kernel is ported to HLSL in `runtime/shaders/hlsl/SoftwareRaytracing/TraverseCWBVH.hlsl`.

# Screenshots

## D3D12 (Windows)
![Toy Raygun D3D12](img/screenshot_windows_d3d12.png?raw=true "Toy Raygun D3D12")

## Vulkan (Linux)
![Toy Raygun Vulkan](img/screenshot_linux_vulkan.png?raw=true "Toy Raygun Vuklan")

## Metal (OSX)
![Toy Raygun Metal](img/screenshot_osx_metal.png?raw=true "Toy Raygun Metal")
