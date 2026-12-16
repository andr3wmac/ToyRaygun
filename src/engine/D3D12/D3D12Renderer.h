/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE

 * This renderer is based on D3D12 Raytracing Sample from:
     https://github.com/microsoft/DirectX-Graphics-Samples/
 * By Microsoft 
*/

#pragma once

#include "engine/Engine.h"
#include "engine/Renderer.h"
#include "engine/SoftwareRT/Wavefront.h"
#include "engine/D3D12/D3D12Shader.h"
#include "engine/D3D12/D3D12Device.h"
#include "engine/Uniforms.h"

#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <DirectXMath.h>
#include <memory>

#include <wrl.h>
using Microsoft::WRL::ComPtr;

struct ImGui_ImplDX12_InitInfo;

class D3D12Renderer : public toyraygun::Renderer
{
    public:
        D3D12Renderer();

        // Setup
        virtual bool init();
        virtual void destroy();
        void uploadScene(const toyraygun::SceneRenderData* scene) override;

        // Rendering
        bool prepareWindowFrame() override;
        virtual void renderFrame();
        virtual void beginImGuiFrame();

        // Capture
        virtual bool readCapture(std::vector<uint8_t>& rgbaOut);

    private:

        // Index Buffer Type
        typedef UINT32 Index;

        // Vertex Buffer Type
        struct Vertex
        {
            DirectX::XMFLOAT3 position;
            DirectX::XMFLOAT3 normal;
            DirectX::XMFLOAT3 color;
            DirectX::XMFLOAT2 texCoord;
        };

        static const UINT kDefaultSwapChainBuffers = 3;
        std::unique_ptr<D3D12Device> m_device;

        // We'll allocate space for several of these and they will need to be padded for alignment.
        static_assert(sizeof(toyraygun::Uniforms) < D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT, "Checking the size here.");

        union AlignedSceneConstantBuffer
        {
            toyraygun::Uniforms constants;
            uint8_t alignmentPadding[D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT];
        };
        AlignedSceneConstantBuffer* m_mappedConstantData;
        ComPtr<ID3D12Resource>      m_perFrameConstants;

        // DirectX Raytracing (DXR) attributes
        ComPtr<ID3D12Device5>              m_dxrDevice;
        ComPtr<ID3D12GraphicsCommandList5> m_dxrCommandList;
        ComPtr<ID3D12StateObject>          m_dxrStateObject;

        // Root signatures
        ComPtr<ID3D12RootSignature> m_raytracingGlobalRootSignature;
        ComPtr<ID3D12RootSignature> m_raytracingLocalRootSignature;

        // Descriptors
        ComPtr<ID3D12DescriptorHeap> m_descriptorHeap;
        UINT m_descriptorsAllocated;
        UINT m_descriptorSize;
    
        // Scene
        toyraygun::Uniforms m_sceneCB[kDefaultSwapChainBuffers];
        D3D12Buffer m_indexBuffer;
        D3D12Buffer m_vertexBuffer;
        D3D12Buffer m_materialIDBuffer;
        D3D12Buffer m_textureIndexBuffer;

        // Bindless textures: their SRVs are next to each other in the descriptor heap, and the
        // shaders index them as an unbounded array starting at this handle.
        std::vector<ComPtr<ID3D12Resource>> m_sceneTextures;
        D3D12_GPU_DESCRIPTOR_HANDLE m_sceneTexturesGPUHandle;

        // Acceleration structure
        ComPtr<ID3D12Resource> m_bottomLevelAccelerationStructure;
        ComPtr<ID3D12Resource> m_topLevelAccelerationStructure;

        // Raytracing input
        D3D12Texture m_randomTexture;

        // Raytracing output
        D3D12Texture m_raytracingOutput;

        // Raytracing shader tables
        static const wchar_t* kPrimaryHitGroupName;
        static const wchar_t* kShadowHitGroupName;
        ComPtr<ID3D12Resource> m_missShaderTable;
        ComPtr<ID3D12Resource> m_hitGroupShaderTable;
        ComPtr<ID3D12Resource> m_rayGenShaderTable;

        void createRaytracingPipeline();
        void performRaytracing();

        // Software raytracing: compute passes tracing rays against a CWBVH built on the CPU (see
        // CWBVH.h), used instead of DXR when it isn't available. It's a wavefront path tracer (see
        // Wavefront.h): a compute pipeline per kernel, all with the same root signature. The BVH's
        // nodes and triangles are uploaded as they are into two default heap buffers. The per path
        // buffers hold one element per pixel, so they're recreated with the output textures, reusing
        // their descriptors.
        D3D12Buffer m_cwbvhNodes;
        D3D12Buffer m_cwbvhTriangles;
        D3D12Buffer m_wavefrontPaths;
        D3D12Buffer m_wavefrontHits;
        D3D12Buffer m_wavefrontShadowRays;
        UINT m_wavefrontDescriptorIndices[3];
        ComPtr<ID3D12RootSignature> m_softwareRaytracingRootSignature;
        ComPtr<ID3D12PipelineState> m_wavefrontStateObjects[(int)toyraygun::WavefrontKernel::Count];

        void buildSoftwareBVH(const toyraygun::SceneRenderData* scene);
        void createWavefrontBuffers();
        void createWavefrontPipelines();
        void performSoftwareRaytracing();
        void createDefaultBufferFromData(D3D12Buffer& buffer, const void* data, UINT64 size, const wchar_t* name);

        // Accumulate
        ComPtr<ID3D12RootSignature> m_accumulateRootSignature;
        ComPtr<ID3D12PipelineState> m_accumlateStateObject;
        D3D12Texture m_accumulateOutput;

        void createAccumulatePipeline();
        void performAccumulate();

        // Post Processing
        ComPtr<ID3D12RootSignature> m_postProcessingRootSignature;
        ComPtr<ID3D12PipelineState> m_postProcessingStateObject;
        D3D12Texture m_postProcessingOutput;
        D3D12Buffer m_quadVertexBuffer;
        D3D12_VERTEX_BUFFER_VIEW m_quadVertexBufferView;

        void createPostProcessingPipeline();
        void performPostProcessing();

        // Capture
        ComPtr<ID3D12Resource> m_captureReadback;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT m_captureFootprint;
        bool m_captureRecorded;

        void recordCapture();

        // Dear ImGui. It gets its own shader visible SRV heap, bound just for its draw. Since 1.92 the
        // backend creates and destroys textures (e.g. the font atlas as glyphs are added) and asks for
        // descriptors through callbacks, served from a free list over this heap.
        static const UINT kImGuiSrvHeapSize = 16;
        ComPtr<ID3D12DescriptorHeap> m_imguiSrvHeap;
        UINT m_imguiSrvDescriptorSize;
        std::vector<UINT> m_imguiFreeSrvs;

        bool initImGui();
        void shutdownImGui();
        void renderImGui();
        static void allocImGuiSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* outCpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE* outGpuHandle);
        static void freeImGuiSrv(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle, D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle);

        void createRandomTexture();
        void updateUniforms();
        void createOutputTextures();
        void createTexture(D3D12Texture& texture, DXGI_FORMAT format);

        // Other
        void recreateD3D();
        void createConstantBuffers();
        void createWindowSizeDependentResources();
        void releaseDeviceDependentResources();
        void releaseWindowSizeDependentResources();
        void createRaytracingInterfaces();
        void serializeAndCreateRootSignature(D3D12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>* rootSig);
        void createLocalRootSignatureSubobjects(CD3DX12_STATE_OBJECT_DESC* raytracingPipeline);
        void createDescriptorHeap(const toyraygun::SceneRenderData* scene);
        void buildGeometry(const toyraygun::SceneRenderData* scene);
        void createSceneTextures(const toyraygun::SceneRenderData* scene);
        void buildAccelerationStructures();
        void buildShaderTables();
        UINT allocateDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE* cpuDescriptor, UINT descriptorIndexToUse = UINT_MAX);
        UINT createBufferSRV(D3D12Buffer* buffer, size_t numElements, UINT elementSize);
};
