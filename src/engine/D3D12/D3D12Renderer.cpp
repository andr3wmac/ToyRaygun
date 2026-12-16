/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * This renderer is based on D3D12 Raytracing Sample from:
     https://github.com/microsoft/DirectX-Graphics-Samples/
 * By Microsoft
*/

#include "D3D12Renderer.h"
#include "D3D12Utilities.h"
#include "engine/Engine.h"
#include "engine/SoftwareRT/CWBVH.h"
#include "engine/Texture.h"

#include <bx/math.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <intsafe.h>
#include <iostream>
#include <SDL_syswm.h>

using namespace DirectX;

const wchar_t* D3D12Renderer::kPrimaryHitGroupName = L"PrimaryHitGroup";
const wchar_t* D3D12Renderer::kShadowHitGroupName = L"ShadowHitGroup";

// Samples the scene's textures, register s0 in both the hardware and software raytracing shaders.
static CD3DX12_STATIC_SAMPLER_DESC getSceneSamplerDesc()
{
    return CD3DX12_STATIC_SAMPLER_DESC(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR,
        D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
}

D3D12Renderer::D3D12Renderer() :
    m_sceneTexturesGPUHandle{},
    m_wavefrontDescriptorIndices{ UINT_MAX, UINT_MAX, UINT_MAX },
    m_captureFootprint{},
    m_captureRecorded(false),
    m_imguiSrvDescriptorSize(0)
{

}

bool D3D12Renderer::init()
{
    Renderer::init();

    releaseWindowSizeDependentResources();
    releaseDeviceDependentResources();

    m_device = std::make_unique<D3D12Device>(
        DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_UNKNOWN,
        kDefaultSwapChainBuffers,
        D3D_FEATURE_LEVEL_11_0,
        D3D12Device::c_RequireTearingSupport,
        UINT_MAX
        );

    // Fetch the native window handle from SDL. When headless there's no window and
    // the device renders into offscreen targets instead of a swap chain.
    HWND window = nullptr;
    if (!toyraygun::Engine::instance()->isHeadless())
    {
        SDL_SysWMinfo wmInfo;
        SDL_VERSION(&wmInfo.version);
        if (!SDL_GetWindowWMInfo(toyraygun::Engine::instance()->getWindow(), &wmInfo) || wmInfo.subsystem != SDL_SYSWM_WINDOWS)
        {
            OutputDebugString("ERROR: Failed to get the native Win32 window handle from SDL.\n");
            return false;
        }

        window = wmInfo.info.win.window;
    }

    m_device->SetWindow(window, m_width, m_height);
    const RECT outputSize = m_device->GetOutputSize();
    setViewportSize(outputSize.right, outputSize.bottom);
    m_device->InitializeDXGIAdapter();

    // Without DXR the renderer still works, it just has to trace rays in software.
    m_hardwareRaytracingSupported = m_device->IsRaytracingSupported();
    if (m_raytracingMode == toyraygun::RaytracingMode::Hardware && !m_hardwareRaytracingSupported)
    {
        std::cout << "DirectX Raytracing is not supported by this OS, GPU and/or driver, falling back to software raytracing." << std::endl;
        m_raytracingMode = toyraygun::RaytracingMode::Software;
    }

    m_device->CreateDeviceResources();

    // Scene textures are bindless, and tier 1 hardware doesn't support unbounded descriptor ranges.
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    if (FAILED(m_device->GetD3DDevice()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
        || options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_2)
    {
        std::cerr << "The GPU doesn't support D3D12 resource binding tier 2, which is required." << std::endl;
        return false;
    }

    m_device->createWindowSizeDependentResources();

    if (toyraygun::Engine::instance()->isImGuiEnabled() && !initImGui())
    {
        OutputDebugString("ERROR: Failed to initialize the ImGui D3D12 backend.\n");
        return false;
    }

    return true;
}

// Update camera matrices passed into the shader.
void D3D12Renderer::updateUniforms()
{
    auto bufferIndex = m_device->GetCurrentBackBufferIndex();
    fillUniforms(m_sceneCB[bufferIndex]);
}

// Initialize scene rendering parameters.
void D3D12Renderer::uploadScene(const toyraygun::SceneRenderData* scene)
{
    auto bufferIndex = m_device->GetCurrentBackBufferIndex();

    // Setup uniforms.
    updateUniforms();

    // Apply the initial values to all frames' buffer instances.
    for (auto& sceneCB : m_sceneCB)
    {
        sceneCB = m_sceneCB[bufferIndex];
    }

    // Everything DXR (the raytracing interfaces, pipeline, acceleration structures and shader
    // tables) is only created in hardware mode, the device may not support it at all.
    const bool hardwareRaytracing = (m_raytracingMode == toyraygun::RaytracingMode::Hardware);

    if (hardwareRaytracing)
    {
        // Create raytracing interfaces: raytracing device and commandlist.
        createRaytracingInterfaces();

        // Create a raytracing pipeline state object which defines the binding of shaders, state and resources to be used during raytracing.
        createRaytracingPipeline();
    }

    // Create a heap for descriptors.
    createDescriptorHeap(scene);

    // Build geometry to be used in the sample.
    buildGeometry(scene);
    createSceneTextures(scene);

    if (hardwareRaytracing)
    {
        // Build raytracing acceleration structures from the generated geometry.
        buildAccelerationStructures();
    }
    else
    {
        // Software raytracing traces against a BVH built on the CPU instead.
        buildSoftwareBVH(scene);
    }

    // Create constant buffers for the geometry and the scene.
    createConstantBuffers();

    if (hardwareRaytracing)
    {
        // Build shader tables, which define shaders and their local root arguments.
        buildShaderTables();
    }

    // Create an output 2D texture to store the raytracing result to.
    createWindowSizeDependentResources();

    // Create Pipelines
    if (!hardwareRaytracing)
    {
        createWavefrontPipelines();
    }
    createAccumulatePipeline();
    createPostProcessingPipeline();
}

// Create constant buffers.
void D3D12Renderer::createConstantBuffers()
{
    auto device = m_device->GetD3DDevice();
    auto frameCount = m_device->GetBackBufferCount();
    
    // Create the constant buffer memory and map the CPU and GPU addresses
    const D3D12_HEAP_PROPERTIES uploadHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);

    // Allocate one constant buffer per frame, since it gets updated every frame.
    size_t cbSize = frameCount * sizeof(AlignedSceneConstantBuffer);
    const D3D12_RESOURCE_DESC constantBufferDesc = CD3DX12_RESOURCE_DESC::Buffer(cbSize);

    ThrowIfFailed(device->CreateCommittedResource(
        &uploadHeapProperties,
        D3D12_HEAP_FLAG_NONE,
        &constantBufferDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&m_perFrameConstants)));

    // Map the constant buffer and cache its heap pointers.
    // We don't unmap this until the app closes. Keeping buffer mapped for the lifetime of the resource is okay.
    CD3DX12_RANGE readRange(0, 0);        // We do not intend to read from this resource on the CPU.
    ThrowIfFailed(m_perFrameConstants->Map(0, nullptr, reinterpret_cast<void**>(&m_mappedConstantData)));
}

void D3D12Renderer::serializeAndCreateRootSignature(D3D12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>* rootSig)
{
    auto device = m_device->GetD3DDevice();
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> error;

    ThrowIfFailed(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error), error ? static_cast<char*>(error->GetBufferPointer()) : nullptr);
    ThrowIfFailed(device->CreateRootSignature(1, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&(*rootSig))));
}

// Create raytracing device and command list.
void D3D12Renderer::createRaytracingInterfaces()
{
    auto device = m_device->GetD3DDevice();
    auto commandList = m_device->GetCommandList();

    ThrowIfFailed(device->QueryInterface(IID_PPV_ARGS(&m_dxrDevice)), "Couldn't get DirectX Raytracing interface for the device.\n");
    ThrowIfFailed(commandList->QueryInterface(IID_PPV_ARGS(&m_dxrCommandList)), "Couldn't get DirectX Raytracing interface for the command list.\n");
}

// Local root signature and shader association
// This is a root signature that enables a shader to have unique arguments that come from shader tables.
void D3D12Renderer::createLocalRootSignatureSubobjects(CD3DX12_STATE_OBJECT_DESC* raytracingPipeline)
{
    // Ray gen and miss shaders in this sample are not using a local root signature and thus one is not associated with them.

    // Local root signature to be used in a hit group.
    auto localRootSignature = raytracingPipeline->CreateSubobject<CD3DX12_LOCAL_ROOT_SIGNATURE_SUBOBJECT>();
    localRootSignature->SetRootSignature(m_raytracingLocalRootSignature.Get());
    // Define explicit shader association for the local root signature. 
    {
        auto rootSignatureAssociation = raytracingPipeline->CreateSubobject<CD3DX12_SUBOBJECT_TO_EXPORTS_ASSOCIATION_SUBOBJECT>();
        rootSignatureAssociation->SetSubobjectToAssociate(*localRootSignature);
        rootSignatureAssociation->AddExport(kPrimaryHitGroupName);
        rootSignatureAssociation->AddExport(kShadowHitGroupName);
    }
}

// Create 2D output texture for raytracing.
void D3D12Renderer::createTexture(D3D12Texture& texture, DXGI_FORMAT format)
{
    auto device = m_device->GetD3DDevice();

    // Create the output resource. The dimensions and format should match the swap-chain.
    auto uavDesc = CD3DX12_RESOURCE_DESC::Tex2D(format, m_width, m_height, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    auto defaultHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    ThrowIfFailed(device->CreateCommittedResource(
        &defaultHeapProperties, D3D12_HEAP_FLAG_NONE, &uavDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&texture.resource)));
    NAME_D3D12_OBJECT(texture.resource);

    D3D12_CPU_DESCRIPTOR_HANDLE uavDescriptorHandle;
    texture.uavHeapIndex = allocateDescriptor(&uavDescriptorHandle, texture.uavHeapIndex);
    D3D12_UNORDERED_ACCESS_VIEW_DESC UAVDesc = {};
    UAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(texture.resource.Get(), nullptr, &UAVDesc, uavDescriptorHandle);
    texture.uavGPUHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(m_descriptorHeap->GetGPUDescriptorHandleForHeapStart(), texture.uavHeapIndex, m_descriptorSize);

    // Describe and create a SRV for the texture.
    D3D12_CPU_DESCRIPTOR_HANDLE srvDescriptorHandle;
    texture.srvHeapIndex = allocateDescriptor(&srvDescriptorHandle, texture.srvHeapIndex);
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Format = format;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(texture.resource.Get(), &srvDesc, srvDescriptorHandle);
    texture.srvGPUHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(m_descriptorHeap->GetGPUDescriptorHandleForHeapStart(), texture.srvHeapIndex, m_descriptorSize);
}

void D3D12Renderer::createDescriptorHeap(const toyraygun::SceneRenderData* scene)
{
    auto device = m_device->GetD3DDevice();

    D3D12_DESCRIPTOR_HEAP_DESC descriptorHeapDesc = {};
    // Allocated in order of creation:
    // - index, vertex, material ID and texture index buffer SRVs
    // - scene texture SRVs
    // - software raytracing only: CWBVH node and triangle buffer SRVs
    // - random texture UAV
    // - raytracing output, accumulate and post processing texture UAVs and SRVs
    // - software raytracing only: wavefront path, hit and shadow ray buffer UAVs
    // - fullscreen triangle vertex buffer SRV
    // That's 17 at most besides the scene textures. Window size dependent resources reuse their
    // descriptors when they're recreated.
    descriptorHeapDesc.NumDescriptors = 17 + (UINT)scene->m_textures.size();
    descriptorHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    descriptorHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    descriptorHeapDesc.NodeMask = 0;
    device->CreateDescriptorHeap(&descriptorHeapDesc, IID_PPV_ARGS(&m_descriptorHeap));
    NAME_D3D12_OBJECT(m_descriptorHeap);

    m_descriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

// Build geometry used in the sample.
void D3D12Renderer::buildGeometry(const toyraygun::SceneRenderData* scene)
{
    auto device = m_device->GetD3DDevice();

    // Scene indices are already 32-bit and are uploaded as-is.
    static_assert(sizeof(Index) == sizeof(uint32_t), "Index type must match the scene's 32-bit indices.");
    std::vector<Index> indices = scene->m_indexBuffer;

    std::vector<Vertex> vertices;
    for (size_t i = 0; i < scene->m_vertexBuffer.size(); ++i)
    {
        vertices.push_back({ 
            XMFLOAT3(scene->m_vertexBuffer[i].x, scene->m_vertexBuffer[i].y, scene->m_vertexBuffer[i].z),
            XMFLOAT3(scene->m_normalBuffer[i].x, scene->m_normalBuffer[i].y, scene->m_normalBuffer[i].z),
            XMFLOAT3(scene->m_colorBuffer[i].x, scene->m_colorBuffer[i].y, scene->m_colorBuffer[i].z),
            XMFLOAT2(scene->m_texCoordBuffer[i].u, scene->m_texCoordBuffer[i].v),
        });
    }

    std::vector<uint32_t> materialIDs;
    for (size_t i = 0; i < scene->m_materialIDBuffer.size(); ++i)
    {
        materialIDs.push_back(scene->m_materialIDBuffer[i]);
    }

    std::vector<uint32_t> textureIndices = scene->m_textureIndexBuffer;

    AllocateUploadBuffer(device, indices.data(), sizeof(Index) * indices.size(), &m_indexBuffer.resource);
    AllocateUploadBuffer(device, vertices.data(), sizeof(Vertex) * vertices.size(), &m_vertexBuffer.resource);
    AllocateUploadBuffer(device, materialIDs.data(), sizeof(uint32_t) * materialIDs.size(), &m_materialIDBuffer.resource);
    AllocateUploadBuffer(device, textureIndices.data(), sizeof(uint32_t) * textureIndices.size(), &m_textureIndexBuffer.resource);

    // Raw (ByteAddressBuffer) views count elements in 32-bit words.
    createBufferSRV(&m_indexBuffer, (sizeof(Index) * indices.size()) / sizeof(uint32_t), 0);
    createBufferSRV(&m_vertexBuffer, vertices.size(), sizeof(Vertex));
    createBufferSRV(&m_materialIDBuffer, materialIDs.size(), sizeof(uint32_t));
    createBufferSRV(&m_textureIndexBuffer, textureIndices.size(), sizeof(uint32_t));
}

// Creates the scene's textures and their SRVs, which are allocated one after the other so the
// shaders can index them as an array.
void D3D12Renderer::createSceneTextures(const toyraygun::SceneRenderData* scene)
{
    auto device = m_device->GetD3DDevice();
    auto commandList = m_device->GetCommandList();
    auto commandAllocator = m_device->GetCommandAllocator();

    // The GPU is idle here, nothing else is being recorded.
    ThrowIfFailed(commandAllocator->Reset());
    ThrowIfFailed(commandList->Reset(commandAllocator, nullptr));

    // The sRGB format converts to linear color when sampled.
    const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    const auto defaultHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    const auto uploadHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    std::vector<ComPtr<ID3D12Resource>> uploadBuffers;

    for (size_t i = 0; i < scene->m_textures.size(); ++i)
    {
        const toyraygun::SceneTexture& texture = scene->m_textures[i];

        ComPtr<ID3D12Resource> resource;
        if (texture.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || texture.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        {
            // Use the white texture, which is always the first.
            std::cerr << "Warning: " << texture.path << " is too large for a D3D12 texture (" << texture.width << " x " << texture.height << ")." << std::endl;
            resource = m_sceneTextures[0];
        }
        else
        {
            const auto textureDesc = CD3DX12_RESOURCE_DESC::Tex2D(format, texture.width, texture.height, 1, 1);
            ThrowIfFailed(device->CreateCommittedResource(
                &defaultHeapProperties, D3D12_HEAP_FLAG_NONE, &textureDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&resource)));
            resource->SetName(L"SceneTexture");

            ComPtr<ID3D12Resource> uploadBuffer;
            const auto uploadBufferDesc = CD3DX12_RESOURCE_DESC::Buffer(GetRequiredIntermediateSize(resource.Get(), 0, 1));
            ThrowIfFailed(device->CreateCommittedResource(
                &uploadHeapProperties, D3D12_HEAP_FLAG_NONE, &uploadBufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&uploadBuffer)));

            D3D12_SUBRESOURCE_DATA textureData = {};
            textureData.pData = texture.pixels.data();
            textureData.RowPitch = (LONG_PTR)texture.width * 4;
            textureData.SlicePitch = textureData.RowPitch * texture.height;
            UpdateSubresources(commandList, resource.Get(), uploadBuffer.Get(), 0, 0, 1, &textureData);
            uploadBuffers.push_back(uploadBuffer);

            const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(
                resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            commandList->ResourceBarrier(1, &barrier);
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Format = format;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;

        D3D12_CPU_DESCRIPTOR_HANDLE srvDescriptorHandle;
        const UINT descriptorIndex = allocateDescriptor(&srvDescriptorHandle);
        device->CreateShaderResourceView(resource.Get(), &srvDesc, srvDescriptorHandle);
        if (i == 0)
        {
            m_sceneTexturesGPUHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(m_descriptorHeap->GetGPUDescriptorHandleForHeapStart(), descriptorIndex, m_descriptorSize);
        }

        m_sceneTextures.push_back(resource);
    }

    m_device->ExecuteCommandList();
    // Keep the upload buffers alive until the copies have finished.
    m_device->WaitForGpu();
}

// Build acceleration structures needed for raytracing.
void D3D12Renderer::buildAccelerationStructures()
{
    auto device = m_device->GetD3DDevice();
    auto commandList = m_device->GetCommandList();
    auto commandQueue = m_device->GetCommandQueue();
    auto commandAllocator = m_device->GetCommandAllocator();

    // Reset the command list for the acceleration structure construction.
    commandList->Reset(commandAllocator, nullptr);

    D3D12_RAYTRACING_GEOMETRY_DESC geometryDesc = {};
    geometryDesc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometryDesc.Triangles.IndexBuffer = m_indexBuffer.resource->GetGPUVirtualAddress();
    ThrowIfFailed(UInt64ToUInt(m_indexBuffer.resource->GetDesc().Width / sizeof(Index), &geometryDesc.Triangles.IndexCount));
    geometryDesc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
    geometryDesc.Triangles.Transform3x4 = 0;
    geometryDesc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    ThrowIfFailed(UInt64ToUInt(m_vertexBuffer.resource->GetDesc().Width / sizeof(Vertex), &geometryDesc.Triangles.VertexCount));
    geometryDesc.Triangles.VertexBuffer.StartAddress = m_vertexBuffer.resource->GetGPUVirtualAddress();
    geometryDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(Vertex);

    // Mark the geometry as opaque. 
    // PERFORMANCE TIP: mark geometry as opaque whenever applicable as it can enable important ray processing optimizations.
    // Note: When rays encounter opaque geometry an any hit shader will not be executed whether it is present or not.
    geometryDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;

    // Get required sizes for an acceleration structure.
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS buildFlags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bottomLevelBuildDesc = {};
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS &bottomLevelInputs = bottomLevelBuildDesc.Inputs;
    bottomLevelInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottomLevelInputs.Flags = buildFlags;
    bottomLevelInputs.NumDescs = 1;
    bottomLevelInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottomLevelInputs.pGeometryDescs = &geometryDesc;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC topLevelBuildDesc = {};
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS &topLevelInputs = topLevelBuildDesc.Inputs;
    topLevelInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    topLevelInputs.Flags = buildFlags;
    topLevelInputs.NumDescs = 1;
    topLevelInputs.pGeometryDescs = nullptr;
    topLevelInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO topLevelPrebuildInfo = {};
    m_dxrDevice->GetRaytracingAccelerationStructurePrebuildInfo(&topLevelInputs, &topLevelPrebuildInfo);
    ThrowIfFalse(topLevelPrebuildInfo.ResultDataMaxSizeInBytes > 0);

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bottomLevelPrebuildInfo = {};
    m_dxrDevice->GetRaytracingAccelerationStructurePrebuildInfo(&bottomLevelInputs, &bottomLevelPrebuildInfo);
    ThrowIfFalse(bottomLevelPrebuildInfo.ResultDataMaxSizeInBytes > 0);

    ComPtr<ID3D12Resource> scratchResource;
    AllocateUAVBuffer(device, std::max(topLevelPrebuildInfo.ScratchDataSizeInBytes, bottomLevelPrebuildInfo.ScratchDataSizeInBytes), &scratchResource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"ScratchResource");

    // Allocate resources for acceleration structures.
    // Acceleration structures can only be placed in resources that are created in the default heap (or custom heap equivalent). 
    // Default heap is OK since the application doesn’t need CPU read/write access to them. 
    // The resources that will contain acceleration structures must be created in the state D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, 
    // and must have resource flag D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS. The ALLOW_UNORDERED_ACCESS requirement simply acknowledges both: 
    //  - the system will be doing this type of access in its implementation of acceleration structure builds behind the scenes.
    //  - from the app point of view, synchronization of writes/reads to acceleration structures is accomplished using UAV barriers.
    {
        D3D12_RESOURCE_STATES initialResourceState = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
        
        AllocateUAVBuffer(device, bottomLevelPrebuildInfo.ResultDataMaxSizeInBytes, &m_bottomLevelAccelerationStructure, initialResourceState, L"BottomLevelAccelerationStructure");
        AllocateUAVBuffer(device, topLevelPrebuildInfo.ResultDataMaxSizeInBytes, &m_topLevelAccelerationStructure, initialResourceState, L"TopLevelAccelerationStructure");
    }
    
    // Create an instance desc for the bottom-level acceleration structure.
    ComPtr<ID3D12Resource> instanceDescs;   
    D3D12_RAYTRACING_INSTANCE_DESC instanceDesc = {};
    instanceDesc.Transform[0][0] = instanceDesc.Transform[1][1] = instanceDesc.Transform[2][2] = 1;
    instanceDesc.InstanceMask = 1;
    instanceDesc.AccelerationStructure = m_bottomLevelAccelerationStructure->GetGPUVirtualAddress();
    AllocateUploadBuffer(device, &instanceDesc, sizeof(instanceDesc), &instanceDescs, L"InstanceDescs");

    // Bottom Level Acceleration Structure desc
    {
        bottomLevelBuildDesc.ScratchAccelerationStructureData = scratchResource->GetGPUVirtualAddress();
        bottomLevelBuildDesc.DestAccelerationStructureData = m_bottomLevelAccelerationStructure->GetGPUVirtualAddress();
    }

    // Top Level Acceleration Structure desc
    {
        topLevelBuildDesc.DestAccelerationStructureData = m_topLevelAccelerationStructure->GetGPUVirtualAddress();
        topLevelBuildDesc.ScratchAccelerationStructureData = scratchResource->GetGPUVirtualAddress();
        topLevelBuildDesc.Inputs.InstanceDescs = instanceDescs->GetGPUVirtualAddress();
    }

    auto BuildAccelerationStructure = [&](auto* raytracingCommandList)
    {
        raytracingCommandList->BuildRaytracingAccelerationStructure(&bottomLevelBuildDesc, 0, nullptr);
        const auto bottomLevelBarrier = CD3DX12_RESOURCE_BARRIER::UAV(m_bottomLevelAccelerationStructure.Get());
        commandList->ResourceBarrier(1, &bottomLevelBarrier);
        raytracingCommandList->BuildRaytracingAccelerationStructure(&topLevelBuildDesc, 0, nullptr);
    };

    // Build acceleration structure.
    BuildAccelerationStructure(m_dxrCommandList.Get());
    
    // Kick off acceleration structure construction.
    m_device->ExecuteCommandList();

    // Wait for GPU to finish as the locally created temporary GPU resources will get released once we go out of scope.
    m_device->WaitForGpu();
}

// Build shader tables.
// This encapsulates all shader records - shaders and the arguments for their local root signatures.
void D3D12Renderer::buildShaderTables()
{
    auto device = m_device->GetD3DDevice();

    void* rayGenShaderIdentifier;
    void* missShaderIdentifier;
    void* hitGroupShaderIdentifier;
    void* shadowHitGroupShaderIdentifier;
    void* shadowMissShaderIdentifier;

    Shader* rtShader = getShader("Raytracing");

    auto GetShaderIdentifiers = [&](auto* stateObjectProperties)
    {
        rayGenShaderIdentifier = stateObjectProperties->GetShaderIdentifier(rtShader->getFunctionW(toyraygun::ShaderFunctionType::RayGen).c_str());
        missShaderIdentifier = stateObjectProperties->GetShaderIdentifier(rtShader->getFunctionW(toyraygun::ShaderFunctionType::Miss).c_str());
        hitGroupShaderIdentifier = stateObjectProperties->GetShaderIdentifier(kPrimaryHitGroupName);
        shadowHitGroupShaderIdentifier = stateObjectProperties->GetShaderIdentifier(kShadowHitGroupName);
        shadowMissShaderIdentifier = stateObjectProperties->GetShaderIdentifier(rtShader->getFunctionW(toyraygun::ShaderFunctionType::ShadowMiss).c_str());
    };

    // Get shader identifiers.
    UINT shaderIdentifierSize;
    {
        ComPtr<ID3D12StateObjectProperties> stateObjectProperties;
        ThrowIfFailed(m_dxrStateObject.As(&stateObjectProperties));
        GetShaderIdentifiers(stateObjectProperties.Get());
        shaderIdentifierSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
    }

    // Ray gen shader table
    {
        UINT numShaderRecords = 1;
        UINT shaderRecordSize = shaderIdentifierSize;
        ShaderTable rayGenShaderTable(device, numShaderRecords, shaderRecordSize, L"RayGenShaderTable");
        rayGenShaderTable.push_back(ShaderRecord(rayGenShaderIdentifier, shaderIdentifierSize));
        m_rayGenShaderTable = rayGenShaderTable.GetResource();
    }

    // Miss shader table
    {
        UINT numShaderRecords = 2;
        UINT shaderRecordSize = shaderIdentifierSize;
        ShaderTable missShaderTable(device, numShaderRecords, shaderRecordSize, L"MissShaderTable");
        missShaderTable.push_back(ShaderRecord(missShaderIdentifier, shaderIdentifierSize));
        missShaderTable.push_back(ShaderRecord(shadowMissShaderIdentifier, shaderIdentifierSize));
        m_missShaderTable = missShaderTable.GetResource();
    }

    // Hit group shader table
    {
        UINT numShaderRecords = 2;
        UINT shaderRecordSize = shaderIdentifierSize;
        ShaderTable hitGroupShaderTable(device, numShaderRecords, shaderRecordSize, L"HitGroupShaderTable");
        hitGroupShaderTable.push_back(ShaderRecord(hitGroupShaderIdentifier, shaderIdentifierSize));
        hitGroupShaderTable.push_back(ShaderRecord(shadowHitGroupShaderIdentifier, shaderIdentifierSize));
        m_hitGroupShaderTable = hitGroupShaderTable.GetResource();
    }
}

void D3D12Renderer::createOutputTextures()
{
    createTexture(m_raytracingOutput, DXGI_FORMAT_R32G32B32A32_FLOAT);
    createTexture(m_accumulateOutput, DXGI_FORMAT_R32G32B32A32_FLOAT);
    createTexture(m_postProcessingOutput, m_device->GetBackBufferFormat());
}

// Create resources that are dependent on the size of the main window.
void D3D12Renderer::createWindowSizeDependentResources()
{
    createRandomTexture();
    createOutputTextures();
    if (m_raytracingMode == toyraygun::RaytracingMode::Software)
    {
        createWavefrontBuffers();
    }
    updateUniforms();
}

// Release resources that are dependent on the size of the main window.
void D3D12Renderer::releaseWindowSizeDependentResources()
{
    m_raytracingOutput.resource.Reset();
    m_accumulateOutput.resource.Reset();
    m_postProcessingOutput.resource.Reset();
    m_randomTexture.resource.Reset();
    m_wavefrontPaths.resource.Reset();
    m_wavefrontHits.resource.Reset();
    m_wavefrontShadowRays.resource.Reset();
    m_captureReadback.Reset();
    m_captureRecorded = false;
}

// Release all resources that depend on the device.
void D3D12Renderer::releaseDeviceDependentResources()
{
    m_raytracingGlobalRootSignature.Reset();
    m_raytracingLocalRootSignature.Reset();
    m_accumulateRootSignature.Reset();
    m_accumlateStateObject.Reset();

    m_dxrDevice.Reset();
    m_dxrCommandList.Reset();
    m_dxrStateObject.Reset();

    m_descriptorHeap.Reset();
    m_descriptorsAllocated = 0;
    m_indexBuffer.resource.Reset();
    m_vertexBuffer.resource.Reset();
    m_materialIDBuffer.resource.Reset();
    m_textureIndexBuffer.resource.Reset();
    m_sceneTextures.clear();
    m_perFrameConstants.Reset();
    m_rayGenShaderTable.Reset();
    m_missShaderTable.Reset();
    m_hitGroupShaderTable.Reset();

    m_bottomLevelAccelerationStructure.Reset();
    m_topLevelAccelerationStructure.Reset();

    m_cwbvhNodes.resource.Reset();
    m_cwbvhTriangles.resource.Reset();
    m_softwareRaytracingRootSignature.Reset();
    for (ComPtr<ID3D12PipelineState>& stateObject : m_wavefrontStateObjects)
    {
        stateObject.Reset();
    }

    m_randomTexture.Reset();
    m_raytracingOutput.Reset();
    m_accumulateOutput.Reset();
    m_postProcessingOutput.Reset();
}

void D3D12Renderer::recreateD3D()
{
    // Give GPU a chance to finish its execution in progress.
    try
    {
        m_device->WaitForGpu();
    }
    catch (HrException&)
    {
        // Do nothing, currently attached adapter is unresponsive.
    }
    m_device->HandleDeviceLost();
}

bool D3D12Renderer::prepareWindowFrame()
{
    if (m_device->UpdateWindowSize())
    {
        // The device has finished prior GPU work, so the textures and their descriptors can be replaced.
        const RECT outputSize = m_device->GetOutputSize();
        setViewportSize(outputSize.right, outputSize.bottom);
        updateCamera();
        releaseWindowSizeDependentResources();
        createWindowSizeDependentResources();
    }

    return m_device->IsWindowVisible();
}

// Render the scene.
void D3D12Renderer::renderFrame()
{
    if (!m_device->IsWindowVisible())
    {
        return;
    }

    // Base class does some house keeping.
    Renderer::renderFrame();

    m_device->Prepare();

    updateUniforms();

    if (m_raytracingMode == toyraygun::RaytracingMode::Hardware)
    {
        performRaytracing();
    }
    else
    {
        performSoftwareRaytracing();
    }
    performAccumulate();
    performPostProcessing();

    if (m_captureRequested)
    {
        recordCapture();
        m_captureRequested = false;
    }

    m_device->Present(D3D12_RESOURCE_STATE_PRESENT);
}

// Copy the current back buffer into a CPU readable buffer. Called after post processing
// has transitioned the back buffer to the PRESENT state.
void D3D12Renderer::recordCapture()
{
    auto device = m_device->GetD3DDevice();
    auto commandList = m_device->GetCommandList();
    auto renderTarget = m_device->GetRenderTarget();

    D3D12_RESOURCE_DESC renderTargetDesc = renderTarget->GetDesc();
    if (renderTargetDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
    {
        OutputDebugString("ERROR: Frame capture only supports R8G8B8A8_UNORM back buffers.\n");
        return;
    }

    // Texture rows are padded to D3D12_TEXTURE_DATA_PITCH_ALIGNMENT in buffers, the footprint describes the layout.
    UINT64 readbackSize = 0;
    device->GetCopyableFootprints(&renderTargetDesc, 0, 1, 0, &m_captureFootprint, nullptr, nullptr, &readbackSize);

    // Reuse the readback buffer until the output size changes.
    if (!m_captureReadback)
    {
        CD3DX12_HEAP_PROPERTIES readbackHeapProperties(D3D12_HEAP_TYPE_READBACK);
        CD3DX12_RESOURCE_DESC readbackDesc = CD3DX12_RESOURCE_DESC::Buffer(readbackSize);
        ThrowIfFailed(device->CreateCommittedResource(
            &readbackHeapProperties,
            D3D12_HEAP_FLAG_NONE,
            &readbackDesc,
            D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr,
            IID_PPV_ARGS(&m_captureReadback)));
        NAME_D3D12_OBJECT(m_captureReadback);
    }
    ThrowIfFalse(m_captureReadback->GetDesc().Width >= readbackSize, "Capture readback buffer is too small.\n");

    D3D12_RESOURCE_BARRIER toCopySource = CD3DX12_RESOURCE_BARRIER::Transition(renderTarget, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commandList->ResourceBarrier(1, &toCopySource);

    CD3DX12_TEXTURE_COPY_LOCATION copyDest(m_captureReadback.Get(), m_captureFootprint);
    CD3DX12_TEXTURE_COPY_LOCATION copySource(renderTarget, 0);
    commandList->CopyTextureRegion(&copyDest, 0, 0, 0, &copySource, nullptr);

    D3D12_RESOURCE_BARRIER toPresent = CD3DX12_RESOURCE_BARRIER::Transition(renderTarget, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    commandList->ResourceBarrier(1, &toPresent);

    m_captureRecorded = true;
}

bool D3D12Renderer::readCapture(std::vector<uint8_t>& rgbaOut)
{
    if (!m_captureRecorded)
    {
        return false;
    }

    // Wait for the frame containing the copy to finish on the GPU.
    m_device->WaitForGpu();

    const D3D12_SUBRESOURCE_FOOTPRINT& footprint = m_captureFootprint.Footprint;
    const size_t rowBytes = (size_t)footprint.Width * 4;
    rgbaOut.resize(rowBytes * footprint.Height);

    const size_t offset = (size_t)m_captureFootprint.Offset;
    // The footprint allocates padding between rows, but the last row ends at its pixel data.
    const size_t end = offset + (size_t)(footprint.Height - 1) * footprint.RowPitch + rowBytes;
    D3D12_RANGE readRange = { offset, end };
    uint8_t* mappedData = nullptr;
    ThrowIfFailed(m_captureReadback->Map(0, &readRange, reinterpret_cast<void**>(&mappedData)));

    // Strip the row padding.
    for (UINT y = 0; y < footprint.Height; ++y)
    {
        memcpy(&rgbaOut[y * rowBytes], mappedData + m_captureFootprint.Offset + (size_t)y * footprint.RowPitch, rowBytes);
    }

    D3D12_RANGE writeRange = { 0, 0 }; // Nothing was written by the CPU.
    m_captureReadback->Unmap(0, &writeRange);

    m_captureRecorded = false;
    return true;
}

void D3D12Renderer::destroy()
{
    if (!m_device)
    {
        return;
    }

    // Let GPU finish before releasing D3D resources.
    m_device->WaitForGpu();

    shutdownImGui();

    releaseWindowSizeDependentResources();
    releaseDeviceDependentResources();

    // Releases the swap chain, queue and device. Resources not covered above (e.g. the
    // post processing pipeline) still hold device references until the renderer is deleted,
    // which is when the device is actually freed.
    m_device.reset();
}

// Allocate a descriptor and return its index. 
// If the passed descriptorIndexToUse is valid, it will be used instead of allocating a new one.
UINT D3D12Renderer::allocateDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE* cpuDescriptor, UINT descriptorIndexToUse)
{
    auto descriptorHeapCpuBase = m_descriptorHeap->GetCPUDescriptorHandleForHeapStart();
    if (descriptorIndexToUse >= m_descriptorHeap->GetDesc().NumDescriptors)
    {
        ThrowIfFalse(m_descriptorsAllocated < m_descriptorHeap->GetDesc().NumDescriptors, "The descriptor heap is full, see createDescriptorHeap().\n");
        descriptorIndexToUse = m_descriptorsAllocated++;
    }
    *cpuDescriptor = CD3DX12_CPU_DESCRIPTOR_HANDLE(descriptorHeapCpuBase, descriptorIndexToUse, m_descriptorSize);
    return descriptorIndexToUse;
}

// Create SRV for a buffer.
UINT D3D12Renderer::createBufferSRV(D3D12Buffer* buffer, size_t numElements, UINT elementSize)
{
    auto device = m_device->GetD3DDevice();

    // SRV
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ThrowIfFailed(SizeTToUInt(numElements, &srvDesc.Buffer.NumElements), "Buffer exceeds the Direct3D SRV element limit.\n");
    if (elementSize == 0)
    {
        srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
        srvDesc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        srvDesc.Buffer.StructureByteStride = 0;
    }
    else
    {
        srvDesc.Format = DXGI_FORMAT_UNKNOWN;
        srvDesc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
        srvDesc.Buffer.StructureByteStride = elementSize;
    }
    UINT descriptorIndex = allocateDescriptor(&buffer->cpuDescriptorHandle);
    device->CreateShaderResourceView(buffer->resource.Get(), &srvDesc, buffer->cpuDescriptorHandle);
    buffer->gpuDescriptorHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(m_descriptorHeap->GetGPUDescriptorHandleForHeapStart(), descriptorIndex, m_descriptorSize);
    return descriptorIndex;
}

// Create the per-pixel random texture used by the raytracing shaders.
void D3D12Renderer::createRandomTexture()
{
    auto device = m_device->GetD3DDevice();
    auto commandList = m_device->GetCommandList();
    auto commandAllocator = m_device->GetCommandAllocator();

    // Previous GPU work has completed before creating the window-size dependent resources.
    ThrowIfFailed(commandAllocator->Reset());
    ThrowIfFailed(commandList->Reset(commandAllocator, nullptr));

    const auto uavDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32_UINT, m_width, m_height, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    const auto defaultHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    ThrowIfFailed(device->CreateCommittedResource(
        &defaultHeapProperties, D3D12_HEAP_FLAG_NONE, &uavDesc, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&m_randomTexture.resource)));
    NAME_D3D12_OBJECT(m_randomTexture.resource);

    ComPtr<ID3D12Resource> uploadBuffer;
    const UINT64 uploadBufferSize = GetRequiredIntermediateSize(m_randomTexture.resource.Get(), 0, 1);
    const auto uploadHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    const auto uploadBufferDesc = CD3DX12_RESOURCE_DESC::Buffer(uploadBufferSize);
    ThrowIfFailed(device->CreateCommittedResource(
        &uploadHeapProperties, D3D12_HEAP_FLAG_NONE, &uploadBufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&uploadBuffer)));

    Texture randomTex = Texture::generateRandomTexture(m_width, m_height, 4);
    D3D12_SUBRESOURCE_DATA textureData = {};
    textureData.pData = randomTex.getBufferPointer();
    textureData.RowPitch = randomTex.getBufferStride();
    textureData.SlicePitch = randomTex.getBufferSize();
    UpdateSubresources(commandList, m_randomTexture.resource.Get(), uploadBuffer.Get(), 0, 0, 1, &textureData);
    randomTex.destroy();

    const auto textureBarrier = CD3DX12_RESOURCE_BARRIER::Transition(
        m_randomTexture.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    commandList->ResourceBarrier(1, &textureBarrier);

    D3D12_CPU_DESCRIPTOR_HANDLE uavDescriptorHandle;
    m_randomTexture.uavHeapIndex = allocateDescriptor(&uavDescriptorHandle, m_randomTexture.uavHeapIndex);
    D3D12_UNORDERED_ACCESS_VIEW_DESC UAVDesc = {};
    UAVDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(m_randomTexture.resource.Get(), nullptr, &UAVDesc, uavDescriptorHandle);
    m_randomTexture.uavGPUHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(m_descriptorHeap->GetGPUDescriptorHandleForHeapStart(), m_randomTexture.uavHeapIndex, m_descriptorSize);

    m_device->ExecuteCommandList();
    // Keep the upload buffer alive until the texture copy has finished.
    m_device->WaitForGpu();
}

// Create a raytracing pipeline state object (RTPSO).
// An RTPSO represents a full set of shaders reachable by a DispatchRays() call,
// with all configuration options resolved, such as local signatures and other state.
void D3D12Renderer::createRaytracingPipeline()
{
    auto device = m_device->GetD3DDevice();

    // Global Root Signature
    // This is a root signature that is shared across all raytracing shaders invoked during a DispatchRays() call.
    {
        CD3DX12_DESCRIPTOR_RANGE ranges[7]; // Perfomance TIP: Order from most frequent to least frequent.
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);  // Output
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 2);  // Random Texture
        ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3);  // Index
        ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4);  // Vertex
        ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 5);  // MaterialIDs
        ranges[5].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6);  // TextureIndices
        ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 1); // SceneTextures, unbounded

        CD3DX12_ROOT_PARAMETER rootParameters[9];
        rootParameters[0].InitAsDescriptorTable(1, &ranges[0]); // Output
        rootParameters[1].InitAsShaderResourceView(0);          // Acceleration Structure
        rootParameters[2].InitAsConstantBufferView(0);          // Uniforms
        rootParameters[3].InitAsDescriptorTable(1, &ranges[1]); // Random Texture
        rootParameters[4].InitAsDescriptorTable(1, &ranges[2]); // Index
        rootParameters[5].InitAsDescriptorTable(1, &ranges[3]); // Vertex
        rootParameters[6].InitAsDescriptorTable(1, &ranges[4]); // MaterialIDs
        rootParameters[7].InitAsDescriptorTable(1, &ranges[5]); // TextureIndices
        rootParameters[8].InitAsDescriptorTable(1, &ranges[6]); // SceneTextures

        const auto sampler = getSceneSamplerDesc();
        CD3DX12_ROOT_SIGNATURE_DESC globalRootSignatureDesc(ARRAYSIZE(rootParameters), rootParameters, 1, &sampler);
        serializeAndCreateRootSignature(globalRootSignatureDesc, &m_raytracingGlobalRootSignature);
    }

    // Local Root Signature would go here but not currently in use.

    /* Example of working RTPSO:
    --------------------------------------------------------------------
    | D3D12 State Object 0x000000ADFDCFE7C0: Raytracing Pipeline
    | [0]: DXIL Library 0x0000023088A1E8E0, 11368 bytes
    |  [0]: raygen
    |  [1]: primaryHit
    |  [2]: primaryMiss
    |  [3]: shadowHit
    |  [4]: shadowMiss
    |--------------------------------------------------------------------
    | [1]: Hit Group (PrimaryHitGroup)
    |  [0]: Any Hit Import: [none]
    |  [1]: Closest Hit Import: primaryHit
    |  [2]: Intersection Import: [none]
    |--------------------------------------------------------------------
    | [2]: Hit Group (ShadowHitGroup)
    |  [0]: Any Hit Import: [none]
    |  [1]: Closest Hit Import: shadowHit
    |  [2]: Intersection Import: [none]
    |--------------------------------------------------------------------
    | [3]: Raytracing Shader Config
    |  [0]: Max Payload Size: 16 bytes
    |  [1]: Max Attribute Size: 8 bytes
    |--------------------------------------------------------------------
    | [4]: Local Root Signature 0x0000023089125580
    |--------------------------------------------------------------------
    | [5]: Subobject to Exports Association (Subobject [4])
    |  [0]: PrimaryHitGroup
    |  [1]: ShadowHitGroup
    |--------------------------------------------------------------------
    | [6]: Global Root Signature 0x00000230891260C0
    |--------------------------------------------------------------------
    | [7]: Raytracing Pipeline Config
    |  [0]: Max Recursion Depth: 3
    |--------------------------------------------------------------------
    */

    CD3DX12_STATE_OBJECT_DESC raytracingPipeline{ D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE };

    Shader* rtShader = getShader("Raytracing");

    // [0] : DXIL Library
    // Load precompiled shader that was set for the renderer.
    auto lib = raytracingPipeline.CreateSubobject<CD3DX12_DXIL_LIBRARY_SUBOBJECT>();
    D3D12_SHADER_BYTECODE libdxil = CD3DX12_SHADER_BYTECODE(rtShader->getBufferPointer(), rtShader->getBufferSize());
    lib->SetDXILLibrary(&libdxil);

    // Export each specified function to use in the pipeline.
    {
        std::vector<std::string> functionNames = rtShader->getFunctionNames();
        for (int i = 0; i < functionNames.size(); ++i)
        {
            std::wstring funcNameW = std::wstring(functionNames[i].begin(), functionNames[i].end());
            lib->DefineExport(funcNameW.c_str());
        }
    }

    // [1] : Hit Group
    // A hit group specifies closest hit, any hit and intersection shaders to be executed when a ray intersects the geometry's triangle/AABB.
    // In this sample, we only use triangle geometry with a closest hit shader, so others are not set.
    auto hitGroup = raytracingPipeline.CreateSubobject<CD3DX12_HIT_GROUP_SUBOBJECT>();
    hitGroup->SetClosestHitShaderImport(rtShader->getFunctionW(toyraygun::ShaderFunctionType::ClosestHit).c_str());
    hitGroup->SetHitGroupExport(kPrimaryHitGroupName);
    hitGroup->SetHitGroupType(D3D12_HIT_GROUP_TYPE_TRIANGLES);

    // [2] : Shadow Hit Group
    // A hit group specifies closest hit, any hit and intersection shaders to be executed when a ray intersects the geometry's triangle/AABB.
    // In this sample, we only use triangle geometry with a closest hit shader, so others are not set.
    auto shadowHitGroup = raytracingPipeline.CreateSubobject<CD3DX12_HIT_GROUP_SUBOBJECT>();
    shadowHitGroup->SetClosestHitShaderImport(rtShader->getFunctionW(toyraygun::ShaderFunctionType::ShadowHit).c_str());
    shadowHitGroup->SetHitGroupExport(kShadowHitGroupName);
    shadowHitGroup->SetHitGroupType(D3D12_HIT_GROUP_TYPE_TRIANGLES);

    // [3]: Raytracing Shader Config
    // Defines the maximum sizes in bytes for the ray payload and attribute structure.
    auto shaderConfig = raytracingPipeline.CreateSubobject<CD3DX12_RAYTRACING_SHADER_CONFIG_SUBOBJECT>();
    UINT payloadSize = sizeof(XMFLOAT4) + sizeof(UINT);    // float4 pixelColor
    UINT attributeSize = sizeof(XMFLOAT2);  // float2 barycentrics
    shaderConfig->Config(payloadSize, attributeSize);

    // [4]: Local Root Signature
    // [5]: Subobject to Exports Association
    // This is a root signature that enables a shader to have unique arguments that come from shader tables.
    createLocalRootSignatureSubobjects(&raytracingPipeline);

    // [6]: Global Root Signature
    // This is a root signature that is shared across all raytracing shaders invoked during a DispatchRays() call.
    auto globalRootSignature = raytracingPipeline.CreateSubobject<CD3DX12_GLOBAL_ROOT_SIGNATURE_SUBOBJECT>();
    globalRootSignature->SetRootSignature(m_raytracingGlobalRootSignature.Get());

    // [7]: Raytracing Pipeline Config
    // Defines the maximum TraceRay() recursion depth.
    auto pipelineConfig = raytracingPipeline.CreateSubobject<CD3DX12_RAYTRACING_PIPELINE_CONFIG_SUBOBJECT>();

    // PERFORMANCE TIP: Set max recursion depth as low as needed 
    // as drivers may apply optimization strategies for low recursion depths.
    UINT maxRecursionDepth = 3; // ~ primary rays only. 
    pipelineConfig->Config(maxRecursionDepth);

#if _DEBUG
    PrintStateObjectDesc(raytracingPipeline);
#endif

    // Create the state object.
    ThrowIfFailed(m_dxrDevice->CreateStateObject(raytracingPipeline, IID_PPV_ARGS(&m_dxrStateObject)), "Couldn't create DirectX Raytracing state object.\n");
}

void D3D12Renderer::performRaytracing()
{
    auto commandList = m_device->GetCommandList();
    auto bufferIndex = m_device->GetCurrentBackBufferIndex();

    // Global root signature
    commandList->SetComputeRootSignature(m_raytracingGlobalRootSignature.Get());

    // Copy the updated scene constant buffer to GPU.
    memcpy(&m_mappedConstantData[bufferIndex].constants, &m_sceneCB[bufferIndex], sizeof(m_sceneCB[bufferIndex]));
    auto cbGpuAddress = m_perFrameConstants->GetGPUVirtualAddress() + bufferIndex * sizeof(m_mappedConstantData[0]);

    // Bind the heaps, acceleration structure and dispatch rays.
    commandList->SetDescriptorHeaps(1, m_descriptorHeap.GetAddressOf());

    // Set index and successive vertex buffer decriptor tables
    commandList->SetComputeRootDescriptorTable(0, m_raytracingOutput.uavGPUHandle);
    commandList->SetComputeRootShaderResourceView(1, m_topLevelAccelerationStructure->GetGPUVirtualAddress());
    commandList->SetComputeRootConstantBufferView(2, cbGpuAddress);
    commandList->SetComputeRootDescriptorTable(3, m_randomTexture.uavGPUHandle);
    commandList->SetComputeRootDescriptorTable(4, m_indexBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(5, m_vertexBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(6, m_materialIDBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(7, m_textureIndexBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(8, m_sceneTexturesGPUHandle);

    // Since each shader table has only one shader record, the stride is same as the size.
    D3D12_DISPATCH_RAYS_DESC dispatchDesc = {};

    dispatchDesc.HitGroupTable.StartAddress    = m_hitGroupShaderTable->GetGPUVirtualAddress();
    dispatchDesc.HitGroupTable.SizeInBytes     = m_hitGroupShaderTable->GetDesc().Width;
    dispatchDesc.HitGroupTable.StrideInBytes   = dispatchDesc.HitGroupTable.SizeInBytes / 2;

    dispatchDesc.MissShaderTable.StartAddress  = m_missShaderTable->GetGPUVirtualAddress();
    dispatchDesc.MissShaderTable.SizeInBytes   = m_missShaderTable->GetDesc().Width;
    dispatchDesc.MissShaderTable.StrideInBytes = dispatchDesc.MissShaderTable.SizeInBytes / 2;

    dispatchDesc.RayGenerationShaderRecord.StartAddress = m_rayGenShaderTable->GetGPUVirtualAddress();
    dispatchDesc.RayGenerationShaderRecord.SizeInBytes  = m_rayGenShaderTable->GetDesc().Width;

    dispatchDesc.Width  = m_width;
    dispatchDesc.Height = m_height;
    dispatchDesc.Depth  = 1;

    m_dxrCommandList->SetPipelineState1(m_dxrStateObject.Get());
    m_dxrCommandList->DispatchRays(&dispatchDesc);
}

// Uploads data that's written once and then only read by shaders into a default heap buffer, which
// is GPU local unlike the upload heap the scene buffers live in. That matters for the BVH, which
// traversal reads over and over. Blocks until the copy is done.
void D3D12Renderer::createDefaultBufferFromData(D3D12Buffer& buffer, const void* data, UINT64 size, const wchar_t* name)
{
    auto device = m_device->GetD3DDevice();
    auto commandList = m_device->GetCommandList();
    auto commandAllocator = m_device->GetCommandAllocator();

    // Buffers are always created in the COMMON state, and promoted to COPY_DEST by the copy.
    const auto defaultHeapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    const auto bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(size);
    ThrowIfFailed(device->CreateCommittedResource(
        &defaultHeapProperties, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&buffer.resource)));
    buffer.resource->SetName(name);

    ComPtr<ID3D12Resource> uploadBuffer;
    AllocateUploadBuffer(device, const_cast<void*>(data), size, &uploadBuffer);

    // The GPU is idle here, nothing else is being recorded.
    ThrowIfFailed(commandAllocator->Reset());
    ThrowIfFailed(commandList->Reset(commandAllocator, nullptr));

    commandList->CopyBufferRegion(buffer.resource.Get(), 0, uploadBuffer.Get(), 0, size);
    const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(buffer.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    commandList->ResourceBarrier(1, &barrier);

    m_device->ExecuteCommandList();
    // Keep the upload buffer alive until the copy has finished.
    m_device->WaitForGpu();
}

// Builds the CWBVH on the CPU and uploads it. Read only by the software raytracing pass.
void D3D12Renderer::buildSoftwareBVH(const toyraygun::SceneRenderData* scene)
{
    toyraygun::CWBVH bvh;
    ThrowIfFalse(bvh.build(*scene), "Failed to build the software raytracing BVH.\n");

    const UINT elementSize = sizeof(toyraygun::CWBVH::Float4);
    createDefaultBufferFromData(m_cwbvhNodes, bvh.nodes.data(), bvh.nodes.size() * elementSize, L"CWBVHNodes");
    createDefaultBufferFromData(m_cwbvhTriangles, bvh.triangles.data(), bvh.triangles.size() * elementSize, L"CWBVHTriangles");

    createBufferSRV(&m_cwbvhNodes, bvh.nodes.size(), elementSize);
    createBufferSRV(&m_cwbvhTriangles, bvh.triangles.size(), elementSize);
}

// The per path buffers, one element per pixel. They're GPU local and only ever accessed by the
// kernels, without initial contents: generate writes every path, shade every shadow ray, and shade
// only reads the hits that extend just wrote.
void D3D12Renderer::createWavefrontBuffers()
{
    auto device = m_device->GetD3DDevice();
    const UINT pathCount = (UINT)m_width * (UINT)m_height;

    struct WavefrontBuffer
    {
        D3D12Buffer& buffer;
        UINT stride;
        const wchar_t* name;
    };
    const WavefrontBuffer buffers[] =
    {
        { m_wavefrontPaths, toyraygun::kWavefrontPathStride, L"WavefrontPaths" },
        { m_wavefrontHits, toyraygun::kWavefrontHitStride, L"WavefrontHits" },
        { m_wavefrontShadowRays, toyraygun::kWavefrontShadowRayStride, L"WavefrontShadowRays" },
    };
    static_assert(ARRAYSIZE(buffers) == ARRAYSIZE(m_wavefrontDescriptorIndices), "One descriptor per buffer.");

    for (UINT i = 0; i < ARRAYSIZE(buffers); ++i)
    {
        // Buffers are created in the COMMON state, and promoted to UNORDERED_ACCESS when used.
        AllocateUAVBuffer(device, (UINT64)pathCount * buffers[i].stride, &buffers[i].buffer.resource, D3D12_RESOURCE_STATE_COMMON, buffers[i].name);

        D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
        uavDesc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uavDesc.Format = DXGI_FORMAT_UNKNOWN;
        uavDesc.Buffer.NumElements = pathCount;
        uavDesc.Buffer.StructureByteStride = buffers[i].stride;

        m_wavefrontDescriptorIndices[i] = allocateDescriptor(&buffers[i].buffer.cpuDescriptorHandle, m_wavefrontDescriptorIndices[i]);
        device->CreateUnorderedAccessView(buffers[i].buffer.resource.Get(), nullptr, &uavDesc, buffers[i].buffer.cpuDescriptorHandle);
        buffers[i].buffer.gpuDescriptorHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(m_descriptorHeap->GetGPUDescriptorHandleForHeapStart(), m_wavefrontDescriptorIndices[i], m_descriptorSize);
    }
}

void D3D12Renderer::createWavefrontPipelines()
{
    auto device = m_device->GetD3DDevice();

    // One root signature for all kernels, matching the registers in SoftwareRaytracing/Common.hlsl.
    {
        CD3DX12_DESCRIPTOR_RANGE ranges[12];
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);  // RenderTarget
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 1);  // RandomTexture
        ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);  // Indices
        ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);  // Vertices
        ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2);  // MaterialIDs
        ranges[5].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3);  // CWBVHNodes
        ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4);  // CWBVHTriangles
        ranges[7].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 2);  // Paths
        ranges[8].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 3);  // Hits
        ranges[9].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 4);  // ShadowRays
        ranges[10].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 5); // TextureIndices
        ranges[11].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 1); // SceneTextures, unbounded

        CD3DX12_ROOT_PARAMETER rootParameters[13];
        for (UINT i = 0; i < ARRAYSIZE(ranges); ++i)
        {
            rootParameters[i].InitAsDescriptorTable(1, &ranges[i]);
        }
        rootParameters[12].InitAsConstantBufferView(0);         // uniforms

        const auto sampler = getSceneSamplerDesc();
        CD3DX12_ROOT_SIGNATURE_DESC rootSignatureDesc(ARRAYSIZE(rootParameters), rootParameters, 1, &sampler);
        serializeAndCreateRootSignature(rootSignatureDesc, &m_softwareRaytracingRootSignature);
    }

    for (int i = 0; i < (int)toyraygun::WavefrontKernel::Count; ++i)
    {
        Shader* shader = getShader(toyraygun::getWavefrontKernelInfo((toyraygun::WavefrontKernel)i).shaderName);

        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc = {};
        psoDesc.pRootSignature = m_softwareRaytracingRootSignature.Get();
        psoDesc.CS = CD3DX12_SHADER_BYTECODE(shader->getBufferPointer(), shader->getBufferSize());

        ThrowIfFailed(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&m_wavefrontStateObjects[i])));
        NAME_D3D12_OBJECT_INDEXED(m_wavefrontStateObjects, i);
    }
}

void D3D12Renderer::performSoftwareRaytracing()
{
    auto commandList = m_device->GetCommandList();
    auto bufferIndex = m_device->GetCurrentBackBufferIndex();

    // Every kernel has the same root signature and arguments, they stay bound while the pipeline changes.
    commandList->SetComputeRootSignature(m_softwareRaytracingRootSignature.Get());

    commandList->SetDescriptorHeaps(1, m_descriptorHeap.GetAddressOf());
    commandList->SetComputeRootDescriptorTable(0, m_raytracingOutput.uavGPUHandle);
    commandList->SetComputeRootDescriptorTable(1, m_randomTexture.uavGPUHandle);
    commandList->SetComputeRootDescriptorTable(2, m_indexBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(3, m_vertexBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(4, m_materialIDBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(5, m_cwbvhNodes.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(6, m_cwbvhTriangles.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(7, m_wavefrontPaths.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(8, m_wavefrontHits.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(9, m_wavefrontShadowRays.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(10, m_textureIndexBuffer.gpuDescriptorHandle);
    commandList->SetComputeRootDescriptorTable(11, m_sceneTexturesGPUHandle);

    // Copy the updated scene constant buffer to GPU.
    memcpy(&m_mappedConstantData[bufferIndex].constants, &m_sceneCB[bufferIndex], sizeof(m_sceneCB[bufferIndex]));
    auto cbGpuAddress = m_perFrameConstants->GetGPUVirtualAddress() + bufferIndex * sizeof(m_mappedConstantData[0]);
    commandList->SetComputeRootConstantBufferView(12, cbGpuAddress);

    const UINT groupCount = toyraygun::getWavefrontGroupCount((uint32_t)m_width, (uint32_t)m_height);
    for (toyraygun::WavefrontKernel kernel : toyraygun::kWavefrontSchedule)
    {
        // Each kernel reads and writes what the one before it wrote: the per path buffers and the
        // raytracing output. A UAV barrier on all UAVs covers them. Before the first kernel it also
        // orders the overwrites after the previous frame's accumulate pass, which read the output.
        const D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::UAV(nullptr);
        commandList->ResourceBarrier(1, &barrier);

        commandList->SetPipelineState(m_wavefrontStateObjects[(int)kernel].Get());
        commandList->Dispatch(groupCount, 1, 1);
    }
}

void D3D12Renderer::createAccumulatePipeline()
{
    auto device = m_device->GetD3DDevice();

    // Accumulate Root Signature
    {
        CD3DX12_DESCRIPTOR_RANGE ranges[2]; // Perfomance TIP: Order from most frequent to least frequent.
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);  // output texture
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 1);  // accumulate texture

        CD3DX12_ROOT_PARAMETER rootParameters[3];
        rootParameters[0].InitAsDescriptorTable(1, &ranges[0]);
        rootParameters[1].InitAsDescriptorTable(1, &ranges[1]);
        rootParameters[2].InitAsConstantBufferView(0);

        CD3DX12_ROOT_SIGNATURE_DESC accumRootSignatureDesc(ARRAYSIZE(rootParameters), rootParameters);
        serializeAndCreateRootSignature(accumRootSignatureDesc, &m_accumulateRootSignature);
    }

    Shader* accumulateShader = getShader("Accumulate");

    // Describe and create the compute pipeline state object (PSO).
    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.pRootSignature = m_accumulateRootSignature.Get();
    psoDesc.CS = CD3DX12_SHADER_BYTECODE(accumulateShader->getBufferPointer(), accumulateShader->getBufferSize());

    ThrowIfFailed(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&m_accumlateStateObject)));
    NAME_D3D12_OBJECT(m_accumlateStateObject);
}

// Accumulate output from raytracing.
void D3D12Renderer::performAccumulate()
{
    auto commandList = m_device->GetCommandList();
    auto renderTarget = m_device->GetRenderTarget();
    auto bufferIndex = m_device->GetCurrentBackBufferIndex();

    D3D12_RESOURCE_BARRIER preDispatchBarriers[2];
    preDispatchBarriers[0] = CD3DX12_RESOURCE_BARRIER::UAV(m_raytracingOutput.resource.Get());
    preDispatchBarriers[1] = CD3DX12_RESOURCE_BARRIER::UAV(m_accumulateOutput.resource.Get());
    commandList->ResourceBarrier(ARRAYSIZE(preDispatchBarriers), preDispatchBarriers);

    commandList->SetPipelineState(m_accumlateStateObject.Get());
    commandList->SetComputeRootSignature(m_accumulateRootSignature.Get());

    commandList->SetDescriptorHeaps(1, m_descriptorHeap.GetAddressOf());
    commandList->SetComputeRootDescriptorTable(0, m_raytracingOutput.uavGPUHandle);
    commandList->SetComputeRootDescriptorTable(1, m_accumulateOutput.uavGPUHandle);

    // Copy the updated scene constant buffer to GPU.
    memcpy(&m_mappedConstantData[bufferIndex].constants, &m_sceneCB[bufferIndex], sizeof(m_sceneCB[bufferIndex]));
    auto cbGpuAddress = m_perFrameConstants->GetGPUVirtualAddress() + bufferIndex * sizeof(m_mappedConstantData[0]);
    commandList->SetComputeRootConstantBufferView(2, cbGpuAddress);

    commandList->Dispatch(m_width, m_height, 1);
}

void D3D12Renderer::createPostProcessingPipeline()
{
    auto device = m_device->GetD3DDevice();

    // Root Signature
    {
        D3D12_ROOT_SIGNATURE_FLAGS rootSignatureFlags =
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        CD3DX12_DESCRIPTOR_RANGE ranges[1]; // Perfomance TIP: Order from most frequent to least frequent.
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);

        CD3DX12_ROOT_PARAMETER rootParameters[2];
        rootParameters[0].InitAsDescriptorTable(1, &ranges[0], D3D12_SHADER_VISIBILITY_PIXEL);
        rootParameters[1].InitAsConstantBufferView(0);

        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        sampler.MipLODBias = 0;
        sampler.MaxAnisotropy = 0;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        sampler.MinLOD = 0.0f;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        CD3DX12_ROOT_SIGNATURE_DESC accumRootSignatureDesc(ARRAYSIZE(rootParameters), rootParameters, 1, &sampler, rootSignatureFlags);
        serializeAndCreateRootSignature(accumRootSignatureDesc, &m_postProcessingRootSignature);
    }

    Shader* postProcessingShader = getShader("PostProcessing");

    // Define the vertex input layout.
    D3D12_INPUT_ELEMENT_DESC inputElementDescs[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
    };

    // Describe and create the graphics pipeline state object (PSO).
    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.InputLayout = { inputElementDescs, _countof(inputElementDescs) };
    psoDesc.pRootSignature = m_postProcessingRootSignature.Get();
    psoDesc.VS = CD3DX12_SHADER_BYTECODE(postProcessingShader->getBufferPointer(ShaderFunctionType::Vertex), postProcessingShader->getBufferSize(ShaderFunctionType::Vertex));
    psoDesc.PS = CD3DX12_SHADER_BYTECODE(postProcessingShader->getBufferPointer(ShaderFunctionType::Fragment), postProcessingShader->getBufferSize(ShaderFunctionType::Fragment));
    psoDesc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    psoDesc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    psoDesc.DepthStencilState.DepthEnable = FALSE;
    psoDesc.DepthStencilState.StencilEnable = FALSE;
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    psoDesc.SampleDesc.Count = 1;
    ThrowIfFailed(device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&m_postProcessingStateObject)));
    NAME_D3D12_OBJECT(m_postProcessingStateObject);

    struct QuadVertex
    {
        XMFLOAT3 position;
        XMFLOAT2 uv;
    };

    // Instead of a full screen quad we use a triangle thats twice the width and height
    // of the screen, then double the UVs so they're 0-1 over the area of the screen.
    QuadVertex vertices[] = {
        { XMFLOAT3(-1.0f,  1.0f, 0.0f), XMFLOAT2(0.0f, 0.0f) }, // Top Left
        { XMFLOAT3( 3.0f,  1.0f, 0.0f), XMFLOAT2(2.0f, 0.0f) }, // Top Right
        { XMFLOAT3(-1.0f, -3.0f, 0.0f), XMFLOAT2(0.0f, 2.0f) }, // Bottom Left
    };

    AllocateUploadBuffer(device, vertices, sizeof(vertices), &m_quadVertexBuffer.resource);
    createBufferSRV(&m_quadVertexBuffer, _countof(vertices), sizeof(QuadVertex));

    m_quadVertexBufferView.BufferLocation = m_quadVertexBuffer.resource->GetGPUVirtualAddress();
    m_quadVertexBufferView.StrideInBytes = sizeof(QuadVertex);
    m_quadVertexBufferView.SizeInBytes = sizeof(vertices);
}

// Copy the raytracing output to the backbuffer.
void D3D12Renderer::performPostProcessing()
{
    auto commandList = m_device->GetCommandList();
    auto renderTarget = m_device->GetRenderTarget();
    auto bufferIndex = m_device->GetCurrentBackBufferIndex();

    D3D12_RESOURCE_BARRIER preDrawBarriers[1];
    preDrawBarriers[0] = CD3DX12_RESOURCE_BARRIER::Transition(m_accumulateOutput.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    commandList->ResourceBarrier(ARRAYSIZE(preDrawBarriers), preDrawBarriers);

    commandList->SetPipelineState(m_postProcessingStateObject.Get());
    commandList->SetGraphicsRootSignature(m_postProcessingRootSignature.Get());

    const auto viewport = m_device->GetScreenViewport();
    const auto scissorRect = m_device->GetScissorRect();
    commandList->RSSetViewports(1, &viewport);
    commandList->RSSetScissorRects(1, &scissorRect);

    commandList->SetDescriptorHeaps(1, m_descriptorHeap.GetAddressOf());
    commandList->SetGraphicsRootDescriptorTable(0, m_accumulateOutput.srvGPUHandle);
        
    // Copy the updated scene constant buffer to GPU.
    memcpy(&m_mappedConstantData[bufferIndex].constants, &m_sceneCB[bufferIndex], sizeof(m_sceneCB[bufferIndex]));
    auto cbGpuAddress = m_perFrameConstants->GetGPUVirtualAddress() + bufferIndex * sizeof(m_mappedConstantData[0]);
    commandList->SetGraphicsRootConstantBufferView(1, cbGpuAddress);

    CD3DX12_CPU_DESCRIPTOR_HANDLE rtvHandle = m_device->GetRenderTargetView();
    commandList->OMSetRenderTargets(1, &rtvHandle, FALSE, nullptr);

    // Clear then draw full screen tri.
    const float clearColor[] = { 0.0f, 0.0f, 0.0f, 1.0f };
    commandList->ClearRenderTargetView(rtvHandle, clearColor, 0, nullptr);
    commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commandList->IASetVertexBuffers(0, 1, &m_quadVertexBufferView);
    commandList->DrawInstanced(3, 1, 0, 0);

    // UI on top, while the back buffer is still bound as the render target.
    renderImGui();

    // Switch accumulate back to UAV and indicate that the back buffer will now be used to present.
    D3D12_RESOURCE_BARRIER postDrawBarriers[2];
    postDrawBarriers[0] = CD3DX12_RESOURCE_BARRIER::Transition(m_accumulateOutput.resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    postDrawBarriers[1] = CD3DX12_RESOURCE_BARRIER::Transition(renderTarget, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    commandList->ResourceBarrier(ARRAYSIZE(postDrawBarriers), postDrawBarriers);
}

// ---------------------------------------------------------------------------------------------
// Dear ImGui
// ---------------------------------------------------------------------------------------------

bool D3D12Renderer::initImGui()
{
    auto device = m_device->GetD3DDevice();

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kImGuiSrvHeapSize;
    heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

    if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_imguiSrvHeap))))
    {
        return false;
    }

    NAME_D3D12_OBJECT(m_imguiSrvHeap);
    m_imguiSrvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Hand out the lowest indices first.
    m_imguiFreeSrvs.clear();
    for (UINT i = kImGuiSrvHeapSize; i > 0; --i)
    {
        m_imguiFreeSrvs.push_back(i - 1);
    }

    ImGui_ImplDX12_InitInfo initInfo;
    initInfo.Device = device;
    initInfo.CommandQueue = m_device->GetCommandQueue(); // Used for texture uploads.
    initInfo.NumFramesInFlight = (int)m_device->GetBackBufferCount();
    initInfo.RTVFormat = m_device->GetBackBufferFormat();
    initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
    initInfo.UserData = this;
    initInfo.SrvDescriptorHeap = m_imguiSrvHeap.Get();
    initInfo.SrvDescriptorAllocFn = &D3D12Renderer::allocImGuiSrv;
    initInfo.SrvDescriptorFreeFn = &D3D12Renderer::freeImGuiSrv;

    if (!ImGui_ImplDX12_Init(&initInfo))
    {
        m_imguiSrvHeap.Reset();
        return false;
    }

    m_imguiInitialized = true;
    return true;
}

void D3D12Renderer::beginImGuiFrame()
{
    // Creates the backend's pipelines and texture upload objects on first use.
    if (m_imguiInitialized)
    {
        ImGui_ImplDX12_NewFrame();
    }
}

void D3D12Renderer::shutdownImGui()
{
    if (!m_imguiInitialized)
    {
        return;
    }

    // The GPU must be idle, the backend releases its buffers and textures immediately.
    ImGui_ImplDX12_Shutdown();
    m_imguiSrvHeap.Reset();
    m_imguiFreeSrvs.clear();
    m_imguiInitialized = false;
}

void D3D12Renderer::renderImGui()
{
    if (!m_imguiInitialized)
    {
        return;
    }

    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData == nullptr)
    {
        return;
    }

    // ImGui's textures live in its own heap. Only one CBV/SRV/UAV heap can be bound at a time, and
    // each pass binds the one it needs, so switching here doesn't disturb anything.
    auto commandList = m_device->GetCommandList();
    ID3D12DescriptorHeap* heaps[] = { m_imguiSrvHeap.Get() };
    commandList->SetDescriptorHeaps(ARRAYSIZE(heaps), heaps);

    // Sets its own pipeline, root signature, viewport and scissor, and draws into the bound render target.
    ImGui_ImplDX12_RenderDrawData(drawData, commandList);
}

void D3D12Renderer::allocImGuiSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* outCpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE* outGpuHandle)
{
    D3D12Renderer* renderer = static_cast<D3D12Renderer*>(info->UserData);
    ThrowIfFalse(!renderer->m_imguiFreeSrvs.empty(), "ImGui SRV heap is full, increase kImGuiSrvHeapSize.\n");

    UINT index = renderer->m_imguiFreeSrvs.back();
    renderer->m_imguiFreeSrvs.pop_back();

    ID3D12DescriptorHeap* heap = renderer->m_imguiSrvHeap.Get();
    *outCpuHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(heap->GetCPUDescriptorHandleForHeapStart(), index, renderer->m_imguiSrvDescriptorSize);
    *outGpuHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(), index, renderer->m_imguiSrvDescriptorSize);
}

void D3D12Renderer::freeImGuiSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle)
{
    D3D12Renderer* renderer = static_cast<D3D12Renderer*>(info->UserData);

    SIZE_T heapStart = renderer->m_imguiSrvHeap->GetCPUDescriptorHandleForHeapStart().ptr;
    UINT index = (UINT)((cpuHandle.ptr - heapStart) / renderer->m_imguiSrvDescriptorSize);
    renderer->m_imguiFreeSrvs.push_back(index);
}
