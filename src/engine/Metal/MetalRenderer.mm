/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 
 * This renderer is based on Metal for Accelerating Ray Tracing from:
   https://developer.apple.com/documentation/metalperformanceshaders/metal_for_accelerating_ray_tracing
 * By Apple
 */


#import <simd/simd.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>

#import "MetalRenderer.h"
#include "engine/Renderer.h"
#include "engine/SceneRenderData.h"
#include "engine/Shader.h"
#include "engine/Texture.h"

#include <fstream>
#include <string>
#include <regex>
#include <sstream>
#include <iostream>

#include <SDL.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <imgui.h>
#include <imgui_impl_metal.h>

using namespace simd;
using namespace toyraygun;

static const NSUInteger maxFramesInFlight = 3;
static const size_t alignedUniformsSize = (sizeof(toyraygun::Uniforms) + 255) & ~255;
static const size_t rayStride = 48;
static const size_t intersectionStride = sizeof(MPSIntersectionDistancePrimitiveIndexCoordinates);

@interface _MetalRenderer : NSObject

-(nonnull instancetype)initWithDevice:(nonnull id<MTLDevice>)device
                       parentRenderer:(toyraygun::MetalRenderer*)parent;
- (BOOL)resize:(CGSize)size;
- (void)waitForIdle;

- (void)render:(nullable id<CAMetalDrawable>)surface capture:(nullable std::vector<uint8_t>*)capture;

@end

@implementation _MetalRenderer
{
    id <MTLDevice> _device;
    id <MTLCommandQueue> _queue;
    id <MTLLibrary> _rtLib;
    id <MTLLibrary> _accumulateLib;
    id <MTLLibrary> _postProcessingLib;
    
    MPSTriangleAccelerationStructure *_accelerationStructure;
    MPSRayIntersector *_intersector;
    
    id <MTLBuffer> _vertexPositionBuffer;
    id <MTLBuffer> _indexBuffer;
    id <MTLBuffer> _vertexNormalBuffer;
    id <MTLBuffer> _vertexColorBuffer;
    id <MTLBuffer> _rayBuffer;
    id <MTLBuffer> _shadowRayBuffer;
    id <MTLBuffer> _intersectionBuffer;
    id <MTLBuffer> _uniformBuffer;
    id <MTLBuffer> _triangleMaskBuffer;
    id <MTLBuffer> _vertexTexCoordBuffer;
    id <MTLBuffer> _triangleTextureBuffer;

    // The shader reaches the textures through the handle buffer, this keeps them alive.
    std::vector<id <MTLTexture>> _sceneTextures;
    id <MTLBuffer> _sceneTextureHandleBuffer;
    
    id <MTLComputePipelineState> _rayPipeline;
    id <MTLComputePipelineState> _shadePipeline;
    id <MTLComputePipelineState> _shadowPipeline;
    id <MTLComputePipelineState> _accumulatePipeline;
    id <MTLRenderPipelineState> _copyPipeline;
    
    id <MTLTexture> _renderTargets[2];
    id <MTLTexture> _accumulationTargets[2];
    id <MTLTexture> _randomTexture;
    
    dispatch_semaphore_t _sem;
    CGSize _size;
    NSUInteger _uniformBufferOffset;
    NSUInteger _uniformBufferIndex;
    
@public
    toyraygun::MetalRenderer* _parent;
}

-(nonnull instancetype)initWithDevice:(nonnull id<MTLDevice>)device
                       parentRenderer:(toyraygun::MetalRenderer*)parent;
{
    self = [super init];

    if (self)
    {
        _parent = parent;
        _device = [device retain];
        
        NSLog(@"Metal device: %@", _device.name);
    }

    return self;
}

- (void)dealloc
{
    [_copyPipeline release];
    [_accumulatePipeline release];
    [_shadowPipeline release];
    [_shadePipeline release];
    [_rayPipeline release];
    [_accelerationStructure release];
    [_intersector release];
    [_vertexPositionBuffer release];
    [_indexBuffer release];
    [_vertexNormalBuffer release];
    [_vertexColorBuffer release];
    [_uniformBuffer release];
    [_triangleMaskBuffer release];
    [_vertexTexCoordBuffer release];
    [_triangleTextureBuffer release];
    [_sceneTextureHandleBuffer release];
    for (id <MTLTexture> texture : _sceneTextures)
    {
        [texture release];
    }
    [self releaseSizeDependentResources];
    [_queue release];
    [_device release];
    if (_sem)
    {
        dispatch_release(_sem);
    }
    [super dealloc];
}

- (void)waitForIdle
{
    if (!_sem)
    {
        return;
    }

    for (NSUInteger i = 0; i < maxFramesInFlight; ++i)
    {
        dispatch_semaphore_wait(_sem, DISPATCH_TIME_FOREVER);
    }
    for (NSUInteger i = 0; i < maxFramesInFlight; ++i)
    {
        dispatch_semaphore_signal(_sem);
    }
}

- (void)releaseSizeDependentResources
{
    [_rayBuffer release];
    [_shadowRayBuffer release];
    [_intersectionBuffer release];
    [_randomTexture release];
    _rayBuffer = nil;
    _shadowRayBuffer = nil;
    _intersectionBuffer = nil;
    _randomTexture = nil;

    for (NSUInteger i = 0; i < 2; ++i)
    {
        [_renderTargets[i] release];
        [_accumulationTargets[i] release];
        _renderTargets[i] = nil;
        _accumulationTargets[i] = nil;
    }
    _size = CGSizeMake(0, 0);
}

- (void)createPipelines
{
    NSError *error = NULL;
 
    _queue = [_device newCommandQueue];
    
    // Create compute pipelines will will execute code on the GPU
    MTLComputePipelineDescriptor *computeDescriptor = [[MTLComputePipelineDescriptor alloc] init];

    // Set to YES to allow compiler to make certain optimizations
    computeDescriptor.threadGroupSizeIsMultipleOfThreadExecutionWidth = YES;
    
    // Raytracing
    toyraygun::Shader* rtShader = _parent->getShader("Raytracing");
    _rtLib = (id<MTLLibrary>)rtShader->getCompiledShader();
    
    NSString* rayGenFnName = [NSString stringWithCString:rtShader->getFunction(ShaderFunctionType::RayGen).c_str()
                                                encoding:[NSString defaultCStringEncoding]];
    
    // Generates rays according to view/projection matrices
    computeDescriptor.computeFunction = [_rtLib newFunctionWithName:rayGenFnName];
    
    _rayPipeline = [_device newComputePipelineStateWithDescriptor:computeDescriptor
                                                          options:0
                                                       reflection:nil
                                                            error:&error];
    
    if (!_rayPipeline)
        NSLog(@"Failed to create pipeline state: %@", error);
        
    NSString* closestHitFnName = [NSString stringWithCString:rtShader->getFunction(ShaderFunctionType::ClosestHit).c_str()
                                                encoding:[NSString defaultCStringEncoding]];
    
    // Consumes ray/scene intersection test results to perform shading
    computeDescriptor.computeFunction = [_rtLib newFunctionWithName:closestHitFnName];
    
    _shadePipeline = [_device newComputePipelineStateWithDescriptor:computeDescriptor
                                                          options:0
                                                       reflection:nil
                                                            error:&error];
    
    if (!_shadePipeline)
        NSLog(@"Failed to create pipeline state: %@", error);
    
    NSString* shadowFnName = [NSString stringWithCString:rtShader->getFunction(ShaderFunctionType::ShadowHit).c_str()
                                                encoding:[NSString defaultCStringEncoding]];
    
    // Consumes shadow ray intersection tests to update the output image
    computeDescriptor.computeFunction = [_rtLib newFunctionWithName:shadowFnName];
    
    _shadowPipeline = [_device newComputePipelineStateWithDescriptor:computeDescriptor
                                                             options:0
                                                          reflection:nil
                                                               error:&error];
    
    if (!_shadowPipeline)
        NSLog(@"Failed to create pipeline state: %@", error);
    
    // Accumulate Pipeline
    toyraygun::Shader* accumulateShader = _parent->getShader("Accumulate");
    _accumulateLib = (id<MTLLibrary>)accumulateShader->getCompiledShader();

    NSString* accumulateFnName = [NSString stringWithCString:accumulateShader->getFunction(ShaderFunctionType::Compute).c_str()
                                                    encoding:[NSString defaultCStringEncoding]];
    
    computeDescriptor.computeFunction = [_accumulateLib newFunctionWithName:accumulateFnName];
    
    _accumulatePipeline = [_device newComputePipelineStateWithDescriptor:computeDescriptor
                                                                 options:0
                                                              reflection:nil
                                                                   error:&error];
    
    if (!_accumulatePipeline)
        NSLog(@"Failed to create pipeline state: %@", error);
    
    // Post Processing Pipeline
    toyraygun::Shader* postProcessingShader = _parent->getShader("PostProcessing");
    _postProcessingLib = (id<MTLLibrary>)postProcessingShader->getCompiledShader();
    
    NSString* vertexFnName = [NSString stringWithCString:postProcessingShader->getFunction(ShaderFunctionType::Vertex).c_str()
                                                    encoding:[NSString defaultCStringEncoding]];
    
    NSString* fragmentFnName = [NSString stringWithCString:postProcessingShader->getFunction(ShaderFunctionType::Fragment).c_str()
                                                    encoding:[NSString defaultCStringEncoding]];

    // Copies rendered scene into the MTKView
    MTLRenderPipelineDescriptor *renderDescriptor = [[MTLRenderPipelineDescriptor alloc] init];
    renderDescriptor.sampleCount = 1;
    renderDescriptor.vertexFunction = [_postProcessingLib newFunctionWithName:vertexFnName];
    renderDescriptor.fragmentFunction = [_postProcessingLib newFunctionWithName:fragmentFnName];
    renderDescriptor.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;

    _copyPipeline = [_device newRenderPipelineStateWithDescriptor:renderDescriptor error:&error];
    
    if (!_copyPipeline)
        NSLog(@"Failed to create pipeline state, error %@", error);
}

// Creates the scene's textures and the buffer of handles the shader indexes them through.
- (void)createSceneTextures:(const toyraygun::SceneRenderData*)scene
{
    static_assert(sizeof(MTLResourceID) == 8, "The shader expects an array of 8 byte texture handles.");

    _sceneTextureHandleBuffer = [_device newBufferWithLength:scene->m_textures.size() * sizeof(MTLResourceID) options:MTLResourceStorageModeShared];
    MTLResourceID* handles = (MTLResourceID*)_sceneTextureHandleBuffer.contents;

    for (size_t i = 0; i < scene->m_textures.size(); ++i)
    {
        const toyraygun::SceneTexture& texture = scene->m_textures[i];
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB
                                                                                              width:texture.width height:texture.height mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderRead;

        id<MTLTexture> metalTexture = [_device newTextureWithDescriptor:descriptor];
        if (!metalTexture)
        {
            // Use the white texture, which is always the first.
            NSLog(@"Failed to create a %d x %d texture for %s", texture.width, texture.height, texture.path.c_str());
            handles[i] = handles[0];
            continue;
        }

        [metalTexture replaceRegion:MTLRegionMake2D(0, 0, texture.width, texture.height)
                        mipmapLevel:0
                          withBytes:texture.pixels.data()
                        bytesPerRow:(NSUInteger)texture.width * 4];

        handles[i] = metalTexture.gpuResourceID;
        _sceneTextures.push_back(metalTexture);
    }
}

- (void)loadScene:(const toyraygun::SceneRenderData*)scene
{
    _sem = dispatch_semaphore_create(maxFramesInFlight);
    
    [self createPipelines];
    [self createSceneTextures:scene];
    
    // Uniform buffer contains a few small values which change from frame to frame. We will have up to 3
    // frames in flight at once, so allocate a range of the buffer for each frame. The GPU will read from
    // one chunk while the CPU writes to the next chunk. Each chunk must be aligned to 256 bytes on macOS
    // and 16 bytes on iOS.
    NSUInteger uniformBufferSize = alignedUniformsSize * maxFramesInFlight;
    
    // Vertex data should be stored in private or managed buffers on discrete GPU systems (AMD, NVIDIA).
    // Private buffers are stored entirely in GPU memory and cannot be accessed by the CPU. Managed
    // buffers maintain a copy in CPU memory and a copy in GPU memory.
    MTLResourceOptions options = 0;

#if !TARGET_OS_IPHONE
    options = MTLResourceStorageModeManaged;
#else
    options = MTLResourceStorageModeShared;
#endif
    
    _uniformBuffer = [_device newBufferWithLength:uniformBufferSize options:options];

    // Convert 12-byte vec3s to 16-byte float3s for vertex positions.
    float3* vertices = new float3[scene->m_vertexBuffer.size()];
    for (int i = 0; i < scene->m_vertexBuffer.size(); ++i)
    {
        vertices[i] = { scene->m_vertexBuffer[i].x, scene->m_vertexBuffer[i].y, scene->m_vertexBuffer[i].z };
    }
    
    // Allocate buffers for vertex positions, colors, and normals. Note that each vertex position is a
    // float3, which is a 16 byte aligned type.
    _vertexPositionBuffer = [_device newBufferWithLength:scene->m_vertexBuffer.size() * sizeof(float3) options:options];
    _indexBuffer = [_device newBufferWithLength:scene->m_indexBuffer.size() * sizeof(uint32_t) options:options];
    _vertexColorBuffer = [_device newBufferWithLength:scene->m_colorBuffer.size() * sizeof(bx::Vec3) options:options];
    _vertexNormalBuffer = [_device newBufferWithLength:scene->m_normalBuffer.size() * sizeof(bx::Vec3) options:options];
    _triangleMaskBuffer = [_device newBufferWithLength:scene->m_materialIDBuffer.size() * sizeof(uint32_t) options:options];
    _vertexTexCoordBuffer = [_device newBufferWithLength:scene->m_texCoordBuffer.size() * sizeof(TexCoord) options:options];
    _triangleTextureBuffer = [_device newBufferWithLength:scene->m_textureIndexBuffer.size() * sizeof(uint32_t) options:options];
    
    // Copy vertex data into buffers
    memcpy(_vertexPositionBuffer.contents, &vertices[0], _vertexPositionBuffer.length);
    memcpy(_indexBuffer.contents, &scene->m_indexBuffer[0], _indexBuffer.length);
    memcpy(_vertexColorBuffer.contents, &scene->m_colorBuffer[0], _vertexColorBuffer.length);
    memcpy(_vertexNormalBuffer.contents, &scene->m_normalBuffer[0], _vertexNormalBuffer.length);
    memcpy(_triangleMaskBuffer.contents, &scene->m_materialIDBuffer[0], _triangleMaskBuffer.length);
    memcpy(_vertexTexCoordBuffer.contents, &scene->m_texCoordBuffer[0], _vertexTexCoordBuffer.length);
    memcpy(_triangleTextureBuffer.contents, &scene->m_textureIndexBuffer[0], _triangleTextureBuffer.length);
    
    // Cleanup.
    delete[] vertices;
    
    // When using managed buffers, we need to indicate that we modified the buffer so that the GPU
    // copy can be updated
#if !TARGET_OS_IPHONE
    [_vertexPositionBuffer didModifyRange:NSMakeRange(0, _vertexPositionBuffer.length)];
    [_indexBuffer didModifyRange:NSMakeRange(0, _indexBuffer.length)];
    [_vertexColorBuffer didModifyRange:NSMakeRange(0, _vertexColorBuffer.length)];
    [_vertexNormalBuffer didModifyRange:NSMakeRange(0, _vertexNormalBuffer.length)];
    [_triangleMaskBuffer didModifyRange:NSMakeRange(0, _triangleMaskBuffer.length)];
    [_vertexTexCoordBuffer didModifyRange:NSMakeRange(0, _vertexTexCoordBuffer.length)];
    [_triangleTextureBuffer didModifyRange:NSMakeRange(0, _triangleTextureBuffer.length)];
#endif
    
    // Create a raytracer for our Metal device
    _intersector = [[MPSRayIntersector alloc] initWithDevice:_device];
    
    _intersector.rayDataType = MPSRayDataTypeOriginMaskDirectionMaxDistance;
    _intersector.rayStride = rayStride;
    _intersector.rayMaskOptions = MPSRayMaskOptionPrimitive;
    
    // Create an acceleration structure from our vertex position data
    _accelerationStructure = [[MPSTriangleAccelerationStructure alloc] initWithDevice:_device];
    
    _accelerationStructure.vertexBuffer = _vertexPositionBuffer;
    _accelerationStructure.indexBuffer = _indexBuffer;
    _accelerationStructure.maskBuffer = _triangleMaskBuffer;
    _accelerationStructure.triangleCount = scene->m_indexBuffer.size() / 3;
    
    [_accelerationStructure rebuild];
}

- (BOOL)resize:(CGSize)size
{
    if (CGSizeEqualToSize(size, _size))
    {
        return YES;
    }

    // Drain the frame slots before replacing any resources used by submitted frames.
    [self waitForIdle];
    [self releaseSizeDependentResources];
    
    // Handle window size changes by allocating a buffer large enough to contain one standard ray,
    // one shadow ray, and one ray/triangle intersection result per pixel
    NSUInteger rayCount = (NSUInteger)size.width * (NSUInteger)size.height;
    
    // We use private buffers here because rays and intersection results will be entirely produced
    // and consumed on the GPU
    _rayBuffer = [_device newBufferWithLength:rayStride * rayCount options:MTLResourceStorageModePrivate];
    _shadowRayBuffer = [_device newBufferWithLength:rayStride * rayCount options:MTLResourceStorageModePrivate];
    _intersectionBuffer = [_device newBufferWithLength:intersectionStride * rayCount options:MTLResourceStorageModePrivate];
    
    // Create a render target which the shading kernel can write to
    MTLTextureDescriptor* renderTargetDescriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                                   width:size.width height:size.height mipmapped:NO];

    // Stored in private memory because it will only be read and written from the GPU
    renderTargetDescriptor.storageMode = MTLStorageModePrivate;

    // Indicate that we will read and write the texture from the GPU
    renderTargetDescriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    
    for (NSUInteger i = 0; i < 2; i++) {
        _renderTargets[i] = [_device newTextureWithDescriptor:renderTargetDescriptor];
        _accumulationTargets[i] = [_device newTextureWithDescriptor:renderTargetDescriptor];
    }
    
    renderTargetDescriptor.pixelFormat = MTLPixelFormatR32Uint;
    renderTargetDescriptor.usage = MTLTextureUsageShaderRead;
#if !TARGET_OS_IPHONE
    renderTargetDescriptor.storageMode = MTLStorageModeManaged;
#else
    renderTargetDescriptor.storageMode = MTLStorageModeShared;
#endif
    
    // Generate a texture containing a random integer value for each pixel. This value
    // will be used to decorrelate pixels while drawing pseudorandom numbers from the
    // Halton sequence.
    _randomTexture = [_device newTextureWithDescriptor:renderTargetDescriptor];

    if (!_rayBuffer || !_shadowRayBuffer || !_intersectionBuffer || !_randomTexture ||
        !_renderTargets[0] || !_renderTargets[1] || !_accumulationTargets[0] || !_accumulationTargets[1])
    {
        NSLog(@"Failed to allocate Metal render resources for %.0f x %.0f.", size.width, size.height);
        [self releaseSizeDependentResources];
        return NO;
    }

    toyraygun::Texture randomTex = toyraygun::Texture::generateRandomTexture(size.width, size.height, 4);
    
    [_randomTexture replaceRegion:MTLRegionMake2D(0, 0, size.width, size.height)
                      mipmapLevel:0
                        withBytes:randomTex.getBufferPointer()
                      bytesPerRow:sizeof(uint32_t) * size.width];
    
    randomTex.destroy();
    _size = size;
    _parent->resetAccumulation();
    return YES;
}

- (void)updateUniforms {
    // Update this frame's uniforms
    _uniformBufferOffset = alignedUniformsSize * _uniformBufferIndex;

    toyraygun::Uniforms *uniforms = (toyraygun::Uniforms *)((char *)_uniformBuffer.contents + _uniformBufferOffset);
    
    _parent->fillUniforms(*uniforms);

    // The render targets follow the drawable's size.
    uniforms->width = (unsigned int)_size.width;
    uniforms->height = (unsigned int)_size.height;
    
#if !TARGET_OS_IPHONE
    [_uniformBuffer didModifyRange:NSMakeRange(_uniformBufferOffset, alignedUniformsSize)];
#endif
    
    // Advance to the next slot in the uniform buffer
    _uniformBufferIndex = (_uniformBufferIndex + 1) % maxFramesInFlight;
}

// imguiDrawData, when not null, is drawn on top in the same render pass.
- (void)encodePostProcessing:(id<MTLCommandBuffer>)commandBuffer target:(id<MTLTexture>)target imgui:(ImDrawData*)imguiDrawData
{
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);

    id<MTLRenderCommandEncoder> encoder = [commandBuffer renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:_copyPipeline];
    [encoder setFragmentTexture:_accumulationTargets[0] atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];

    if (imguiDrawData)
    {
        // The Metal backend takes the render pass descriptor in NewFrame to pick a pipeline for the
        // attachment formats. That descriptor only exists here, so NewFrame is called now rather
        // than from MetalRenderer::beginImGuiFrame(). It only records the formats (and creates
        // device objects on first use), so calling it after ImGui::NewFrame()/Render() is fine.
        ImGui_ImplMetal_NewFrame(pass);
        ImGui_ImplMetal_RenderDrawData(imguiDrawData, commandBuffer, encoder);
    }

    [encoder endEncoding];
}

- (void)render:(nullable id<CAMetalDrawable>)surface capture:(nullable std::vector<uint8_t>*)capture
{
    // We are using the uniform buffer to stream uniform data to the GPU, so we need to wait until the oldest
    // GPU frame has completed before we can reuse that space in the buffer.
    dispatch_semaphore_wait(_sem, DISPATCH_TIME_FOREVER);

    // Create a command buffer which will contain our GPU commands
    id <MTLCommandBuffer> commandBuffer = [_queue commandBuffer];

    // When the frame has finished, signal that we can reuse the uniform buffer space from this frame.
    // Note that the contents of completion handlers should be as fast as possible as the GPU driver may
    // have other work scheduled on the underlying dispatch queue.
    [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
        dispatch_semaphore_signal(self->_sem);
    }];

    [self updateUniforms];
    
    NSUInteger width = (NSUInteger)_size.width;
    NSUInteger height = (NSUInteger)_size.height;
    
    // We will launch a rectangular grid of threads on the GPU to generate the rays. Threads are launched in
    // groups called "threadgroups". We need to align the number of threads to be a multiple of the threadgroup
    // size. We indicated when compiling the pipeline that the threadgroup size would be a multiple of the thread
    // execution width (SIMD group size) which is typically 32 or 64 so 8x8 is a safe threadgroup size which
    // should be small to be supported on most devices. A more advanced application would choose the threadgroup
    // size dynamically.
    MTLSize threadsPerThreadgroup = MTLSizeMake(8, 8, 1);
    MTLSize threadgroups = MTLSizeMake((width  + threadsPerThreadgroup.width  - 1) / threadsPerThreadgroup.width,
                                       (height + threadsPerThreadgroup.height - 1) / threadsPerThreadgroup.height,
                                       1);
    
    // First, we will generate rays on the GPU. We create a compute command encoder which will be used to add
    // commands to the command buffer.
    id <MTLComputeCommandEncoder> computeEncoder = [commandBuffer computeCommandEncoder];
    
    // Bind buffers needed by the compute pipeline
    [computeEncoder setBuffer:_uniformBuffer   offset:_uniformBufferOffset atIndex:0];
    [computeEncoder setBuffer:_rayBuffer       offset:0                    atIndex:1];
    
    [computeEncoder setTexture:_randomTexture    atIndex:0];
    [computeEncoder setTexture:_renderTargets[0] atIndex:1];
    
    // Bind the ray generation compute pipeline
    [computeEncoder setComputePipelineState:_rayPipeline];
    
    // Launch threads
    [computeEncoder dispatchThreadgroups:threadgroups threadsPerThreadgroup:threadsPerThreadgroup];
    
    // End the encoder
    [computeEncoder endEncoding];
    
    // We will iterate over the next few kernels several times to allow light to bounce around the scene
    for (int bounce = 0; bounce < 3; bounce++) {
        _intersector.intersectionDataType = MPSIntersectionDataTypeDistancePrimitiveIndexCoordinates;

        // We can then pass the rays to the MPSRayIntersector to compute the intersections with our acceleration structure
        [_intersector encodeIntersectionToCommandBuffer:commandBuffer               // Command buffer to encode into
                                       intersectionType:MPSIntersectionTypeNearest  // Intersection test type
                                              rayBuffer:_rayBuffer                  // Ray buffer
                                        rayBufferOffset:0                           // Offset into ray buffer
                                     intersectionBuffer:_intersectionBuffer         // Intersection buffer (destination)
                               intersectionBufferOffset:0                           // Offset into intersection buffer
                                               rayCount:width * height              // Number of rays
                                  accelerationStructure:_accelerationStructure];    // Acceleration structure
        
        // We launch another pipeline to consume the intersection results and shade the scene
        computeEncoder = [commandBuffer computeCommandEncoder];
        
        [computeEncoder setBuffer:_uniformBuffer      offset:_uniformBufferOffset atIndex:0];
        [computeEncoder setBuffer:_rayBuffer          offset:0                    atIndex:1];
        [computeEncoder setBuffer:_shadowRayBuffer    offset:0                    atIndex:2];
        [computeEncoder setBuffer:_intersectionBuffer offset:0                    atIndex:3];
        [computeEncoder setBuffer:_vertexColorBuffer  offset:0                    atIndex:4];
        [computeEncoder setBuffer:_vertexNormalBuffer offset:0                    atIndex:5];
        [computeEncoder setBuffer:_triangleMaskBuffer offset:0                    atIndex:6];
        [computeEncoder setBytes:&bounce              length:sizeof(bounce)       atIndex:7];
        [computeEncoder setBuffer:_vertexTexCoordBuffer  offset:0                 atIndex:8];
        [computeEncoder setBuffer:_triangleTextureBuffer offset:0                 atIndex:9];
        [computeEncoder setBuffer:_sceneTextureHandleBuffer offset:0              atIndex:10];

        // Metal can't see which textures the handles refer to, so it has to be told to keep them in
        // GPU memory for this pass.
        [computeEncoder useResources:_sceneTextures.data() count:_sceneTextures.size() usage:MTLResourceUsageRead];
        
        [computeEncoder setTexture:_randomTexture    atIndex:0];
        [computeEncoder setTexture:_renderTargets[0] atIndex:1];
        
        [computeEncoder setComputePipelineState:_shadePipeline];
        
        [computeEncoder dispatchThreadgroups:threadgroups threadsPerThreadgroup:threadsPerThreadgroup];
        
        [computeEncoder endEncoding];
        
        // We intersect rays with the scene, except this time we are intersecting shadow rays. We only need
        // to know whether the shadows rays hit anything on the way to the light source, not which triangle
        // was intersected. Therefore, we can use the "any" intersection type to end the intersection search
        // as soon as any intersection is found. This is typically much faster than finding the nearest
        // intersection. We can also use MPSIntersectionDataTypeDistance, because we don't need the triangle
        // index and barycentric coordinates.
        _intersector.intersectionDataType = MPSIntersectionDataTypeDistance;
        
        [_intersector encodeIntersectionToCommandBuffer:commandBuffer
                                       intersectionType:MPSIntersectionTypeAny
                                              rayBuffer:_shadowRayBuffer
                                        rayBufferOffset:0
                                     intersectionBuffer:_intersectionBuffer
                               intersectionBufferOffset:0
                                               rayCount:width * height
                                  accelerationStructure:_accelerationStructure];
        
        // Finally, we launch a kernel which writes the color computed by the shading kernel into the
        // output image, but only if the corresponding shadow ray does not intersect anything on the way to
        // the light. If the shadow ray intersects a triangle before reaching the light source, the original
        // intersection point was in shadow.
        computeEncoder = [commandBuffer computeCommandEncoder];
        
        [computeEncoder setBuffer:_uniformBuffer      offset:_uniformBufferOffset atIndex:0];
        [computeEncoder setBuffer:_shadowRayBuffer    offset:0                    atIndex:1];
        [computeEncoder setBuffer:_intersectionBuffer offset:0                    atIndex:2];
        
        [computeEncoder setTexture:_renderTargets[0] atIndex:0];
        [computeEncoder setTexture:_renderTargets[1] atIndex:1];
        
        [computeEncoder setComputePipelineState:_shadowPipeline];
        
        [computeEncoder dispatchThreadgroups:threadgroups threadsPerThreadgroup:threadsPerThreadgroup];
        
        [computeEncoder endEncoding];
        
        std::swap(_renderTargets[0], _renderTargets[1]);
    }

    // The final kernel averages the current frame's image with all previous frames to reduce noise due
    // random sampling of the scene.
    computeEncoder = [commandBuffer computeCommandEncoder];
        
    [computeEncoder setBuffer:_uniformBuffer      offset:_uniformBufferOffset atIndex:0];
    
    [computeEncoder setTexture:_renderTargets[0]       atIndex:0];
    [computeEncoder setTexture:_accumulationTargets[0] atIndex:1];
    [computeEncoder setTexture:_accumulationTargets[1] atIndex:2];
    
    [computeEncoder setComputePipelineState:_accumulatePipeline];
    
    [computeEncoder dispatchThreadgroups:threadgroups threadsPerThreadgroup:threadsPerThreadgroup];
    
    [computeEncoder endEncoding];
    
    std::swap(_accumulationTargets[0], _accumulationTargets[1]);

    if (surface)
    {
        ImDrawData* imguiDrawData = _parent->isImGuiInitialized() ? ImGui::GetDrawData() : nullptr;
        [self encodePostProcessing:commandBuffer target:surface.texture imgui:imguiDrawData];
        [commandBuffer presentDrawable:surface];
    }

    id<MTLTexture> captureTexture = nil;
    if (capture)
    {
        capture->clear();
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                              width:width height:height mipmapped:NO];
        descriptor.storageMode = MTLStorageModeShared;
        descriptor.usage = MTLTextureUsageRenderTarget;
        captureTexture = [_device newTextureWithDescriptor:descriptor];
        if (captureTexture)
        {
            [self encodePostProcessing:commandBuffer target:captureTexture imgui:nullptr];
        }
    }

    [commandBuffer commit];

    if (captureTexture)
    {
        [commandBuffer waitUntilCompleted];
        if (commandBuffer.status == MTLCommandBufferStatusCompleted)
        {
            capture->resize(width * height * 4);
            [captureTexture getBytes:capture->data() bytesPerRow:width * 4
                          fromRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0];
            for (size_t i = 0; i < capture->size(); i += 4)
            {
                std::swap((*capture)[i], (*capture)[i + 2]);
            }
        }
        else
        {
            NSLog(@"Metal capture failed: %@", commandBuffer.error);
        }
        [captureTexture release];
    }
}

@end

using namespace toyraygun;

bool MetalRenderer::init()
{
    Renderer::init();

    // Metal traces rays with MPSRayIntersector, there's no separate software path here.
    m_hardwareRaytracingSupported = true;
    m_raytracingMode = RaytracingMode::Hardware;
    
    Engine* engine = Engine::instance();
    
    const bool headless = engine->isHeadless();
    CAMetalLayer* swapchain = headless ? nil :
        (__bridge CAMetalLayer *)SDL_RenderGetMetalLayer(engine->getRenderer());
    const id<MTLDevice> gpu = headless ? MTLCreateSystemDefaultDevice() : swapchain.device;
    if (!gpu)
    {
        return false;
    }
    
    // Scene textures are bindless, which takes a Metal 3 GPU (Apple silicon and most Macs since 2017).
    if (![gpu supportsFamily:MTLGPUFamilyMetal3] || gpu.argumentBuffersSupport != MTLArgumentBuffersTier2)
    {
        NSLog(@"%@ doesn't support Metal 3, which is required.", gpu.name);
        if (headless)
        {
            [gpu release];
        }
        return false;
    }
    
    _MetalRenderer* renderer = [[_MetalRenderer alloc] initWithDevice: gpu
                                parentRenderer:this];
    if (headless)
    {
        [gpu release];
    }
    _swapchain = swapchain;
    _renderer = renderer;

    if (headless)
    {
        @autoreleasepool
        {
            return [renderer resize:CGSizeMake(m_width, m_height)];
        }
    }

    if (engine->isImGuiEnabled())
    {
        if (!ImGui_ImplMetal_Init(gpu))
        {
            std::cout << "Failed to initialize the ImGui Metal backend." << std::endl;
            return false;
        }
        m_imguiInitialized = true;
    }

    return true;
}

void MetalRenderer::destroy()
{
    [(_MetalRenderer*)_renderer waitForIdle];
    if (m_imguiInitialized)
    {
        ImGui_ImplMetal_Shutdown();
        m_imguiInitialized = false;
    }

    [(id<CAMetalDrawable>)_drawable release];
    _drawable = nullptr;
    [(_MetalRenderer*)_renderer release];
    _renderer = nullptr;
    _swapchain = nullptr;
}

void MetalRenderer::uploadScene(const SceneRenderData* scene)
{
    _MetalRenderer* renderer = (_MetalRenderer*)_renderer;
    [renderer loadScene:scene];
}

bool MetalRenderer::prepareWindowFrame()
{
    CAMetalLayer* swapchain = (CAMetalLayer*)_swapchain;
    SDL_Window* window = Engine::instance()->getWindow();
    if (!window || (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED))
    {
        return false;
    }

    const CGSize drawableSize = swapchain.drawableSize;
    if (drawableSize.width <= 0 || drawableSize.height <= 0)
    {
        return false;
    }

    @autoreleasepool
    {
        id<CAMetalDrawable> surface = [swapchain nextDrawable];
        if (!surface)
        {
            return false;
        }

        // Use the drawable's pixel dimensions, which can differ from the SDL window's point size.
        const int width = (int)surface.texture.width;
        const int height = (int)surface.texture.height;
        if (![(_MetalRenderer*)_renderer resize:CGSizeMake(width, height)])
        {
            return false;
        }

        if (width != m_width || height != m_height)
        {
            m_capturedPixels.clear();
            setViewportSize(width, height);
            updateCamera();
        }
        _drawable = [surface retain];
        return true;
    }
}

void MetalRenderer::renderFrame()
{
    id<CAMetalDrawable> surface = (id<CAMetalDrawable>)_drawable;
    if (_swapchain && !surface)
    {
        return;
    }

    // Set the frame index and sample count before filling the uniforms.
    Renderer::renderFrame();

    @autoreleasepool
    {
        _MetalRenderer* renderer = (_MetalRenderer*)_renderer;
        [renderer render:surface capture:m_captureRequested ? &m_capturedPixels : nullptr];
        [surface release];
        _drawable = nullptr;
        m_captureRequested = false;
    }
}

bool MetalRenderer::readCapture(std::vector<uint8_t>& rgbaOut)
{
    if (m_capturedPixels.empty())
    {
        return false;
    }

    rgbaOut = std::move(m_capturedPixels);
    m_capturedPixels.clear();
    return true;
}
