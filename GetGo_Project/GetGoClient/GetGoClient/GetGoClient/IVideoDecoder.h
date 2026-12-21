#pragma once
#include <cstdint>
#include <d3d11.h>

class IVideoDecoder {
public:
    virtual ~IVideoDecoder() = default;
    virtual bool Initialize(ID3D11Device* d3dDevice) = 0;
    virtual bool DecodeFrame(const uint8_t* buffer, size_t size) = 0;
    virtual ID3D11Texture2D* GetRenderableTexture() = 0;
};