#pragma once
#include <cstdint>
#include <d3d11.h>
#include <memory>

class IVideoDecoder {
public:
    virtual ~IVideoDecoder() = default;

    // Boots up the decoder and attaches it to the Client's DirectX 11 GPU device
    virtual bool Initialize(ID3D11Device* d3dDevice) = 0;

    // Takes your stitched UDP frame and unzips it into raw pixels
    virtual bool DecodeFrame(const uint8_t* buffer, size_t size) = 0;

    // Hands the raw pixels over to DirectX to draw on the screen
    virtual ID3D11Texture2D* GetRenderableTexture() = 0;
};