/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#include "Texture.h"
#include "engine/Renderer.h"
using namespace toyraygun;

#include <iostream>
#include <bx/math.h>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

// stb_image_write uses sprintf, which MSVC flags as deprecated.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4996)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

bool Texture::writePNG(const std::string& path, int width, int height, int channels, const uint8_t* data)
{
    return stbi_write_png(path.c_str(), width, height, channels, data, width * channels) != 0;
}

Texture Texture::generateRandomTexture(int width, int height, int channels)
{
    Texture randomTexture;
    randomTexture.init(width, height, channels);
    
    uint8_t* randomValues = randomTexture.getBufferPointer();

    // Fixed seed so every renderer gets the same seeds, including one recreated at runtime after
    // switching backend or raytracing mode. 1 is the C standard's default seed, so this matches
    // what the very first call produced before the seed was set explicitly.
    srand(1);

    for (int i = 0; i < (width * height * channels); i++)
    {
        randomValues[i] = rand() % (1024 * 1024);
    }
    
    return randomTexture;
}

void Texture::init(int width, int height, int channels)
{
    m_data = (uint8_t *)malloc(sizeof(uint8_t) * width * height * channels);
    m_width = width;
    m_height = height;
    m_channels = channels;
}

bool Texture::loadFile(std::string path, int channels)
{
    m_data = stbi_load(path.c_str(), &m_width, &m_height, &m_channels, channels);
    if (m_data == NULL)
    {
        return false;
    }

    // stb_image reports the file's channel count even when it converts.
    if (channels != 0)
    {
        m_channels = channels;
    }

    return true;
}

void Texture::destroy()
{
    if (m_data != nullptr)
    {
        free(m_data);
    }
}

uint8_t* Texture::getBufferPointer()
{
    return (uint8_t*)(m_data);
}

size_t Texture::getBufferSize()
{
    return sizeof(uint8_t) * m_width * m_height * m_channels;
}

size_t Texture::getBufferStride()
{
    return sizeof(uint8_t) * m_width * m_channels;
}

int Texture::getWidth()
{
    return m_width;
}

int Texture::getHeight()
{
    return m_height;
}

int Texture::getChannels()
{
    return m_channels;
}
