![Toy Raygun Logo](img/logo.png?raw=true "Toy Raygun Logo")

# What is it?

A fun project to explore the differences between DirectX 12, Metal, and Vulkan raytracing APIs by abstracting them into a simple toy raytracer.

# Features

- DirectX12
- Metal
- Windows & OSX
- Runtime shader compilation
- Cornell Box scene
- SDL2 window and input
- Direct lighting with shadows
- Multi-bounce lighting

# To Be Completed

- Vulkan
- Linux
- OBJ and Texture support

# Usage

Run from the `runtime` folder:

```
ToyRaygun [--backend <name>] [--output <file.png>] [--frames <count>]
```

- `--backend <name>`: rendering backend to use (`d3d12`, `metal`, `vulkan`), defaults to the platform's native API.
- `--output <file.png>`: render headless (no window) and save the final frame as a PNG (currently D3D12 only). Repeat runs on the same machine, driver and build have been bit-identical in practice, but this isn't guaranteed by the APIs; compare across backends, GPUs or drivers with a tolerance.
- `--frames <count>`: number of frames to accumulate before exiting. Defaults to 256 with `--output`, otherwise runs until the window is closed.

# Dependencies

- [bx](https://github.com/bkaradzic/bx) as base library for math, etc.
- [SDL2](https://www.libsdl.org/) for windowing and input.
- [stb](https://github.com/nothings/stb) for image I/O.
- [DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler) (v1.9.2609) compiles the HLSL shaders to DXIL for D3D12 and SPIR-V for Vulkan.
- [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), [volk](https://github.com/zeux/volk) (vulkan-sdk-1.4.363.0) and [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) (v3.5.0) for Vulkan.

# Screenshots

## Metal
![Toy Raygun Metal](img/screenshot_metal.png?raw=true "Toy Raygun Metal")

## D3D12
![Toy Raygun D3D12](img/screenshot_d3d12.png?raw=true "Toy Raygun D3D12")
