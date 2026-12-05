/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#import "MetalShader.h"
using namespace toyraygun;

#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#import "MetalRenderer.h"

bool MetalShader::compile(ShaderType type)
{
    Engine* engine = Engine::instance();
    const bool headless = engine->isHeadless();
    
    id<MTLDevice> device = nil;
    if (headless)
    {
        device = MTLCreateSystemDefaultDevice();
    }
    else
    {
        CAMetalLayer* swapchain = (__bridge CAMetalLayer *)SDL_RenderGetMetalLayer(engine->getRenderer());
        device = swapchain.device;
    }
    if (!device)
    {
        NSLog(@"No Metal device available.");
        return false;
    }
    
    MTLCompileOptions* compileOptions = [MTLCompileOptions new];
    compileOptions.languageVersion = MTLLanguageVersion1_1;
    NSError* compileError = nil;
    
    m_compiledLibrary = [device newLibraryWithSource:[NSString stringWithCString:getSourceText().c_str()
                                                    encoding:[NSString defaultCStringEncoding]]
                                                    options:compileOptions
                                                    error:&compileError];
    [compileOptions release];
    if (headless)
    {
        [device release];
    }

    if (!m_compiledLibrary)
    {
        NSLog(@" Shader Compile Error => %@ ", [compileError userInfo] );
        m_compiledLibrary = nullptr;
        return false;
    }
    
    return true;
}

void* MetalShader::getCompiledShader(ShaderFunctionType type)
{
    return m_compiledLibrary;
}
