/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 */

#ifndef TEXTURE_HEADER_GUARD
#define TEXTURE_HEADER_GUARD

#include <vector>
#include <bx/math.h>
#include <string>

namespace toyraygun
{
    class Texture
    {
        protected:
            void* m_data;
            int m_width;
            int m_height;
            int m_channels;
        
        public:
            static Texture generateRandomTexture(int width, int height, int channels);

            // Writes tightly packed 8-bit pixel data to a PNG file.
            static bool writePNG(const std::string& path, int width, int height, int channels, const uint8_t* data);
        
            virtual void init(int width, int height, int channels);

            // channels: convert to this many channels, 0 keeps what the file has.
            virtual bool loadFile(std::string path, int channels = 0);
            virtual void destroy();

            virtual uint8_t* getBufferPointer();
            virtual size_t getBufferSize();
            virtual size_t getBufferStride();
        
            virtual int getWidth();
            virtual int getHeight();
            virtual int getChannels();
    };
}

#endif // TEXTURE_HEADER_GUARD
