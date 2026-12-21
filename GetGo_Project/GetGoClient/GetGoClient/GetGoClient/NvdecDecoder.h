#pragma once
#include "IVideoDecoder.h"
#include <d3d11.h>
#include <cuda.h>
#include <cudaD3D11.h>
#include "nvcuvid.h"

class NvdecDecoder : public IVideoDecoder {
public:
    NvdecDecoder();
    ~NvdecDecoder() override;

    bool             Initialize(ID3D11Device* d3dDevice) override;
    bool             DecodeFrame(const uint8_t* buffer, size_t size) override;
    ID3D11Texture2D* GetRenderableTexture() override;

private:
    CUcontext        cuContext_ = nullptr;
    CUvideoctxlock   ctxLock_ = nullptr;
    CUvideoparser    parser_ = nullptr;
    CUvideodecoder   decoder_ = nullptr;

    ID3D11Device* d3dDevice_ = nullptr;
    ID3D11DeviceContext* d3dContext_ = nullptr;

    // THE FIX: Single shared texture.
    // CUDA writes decoded NV12 pixels here.
    // DirectX shader reads NV12 SRVs from here.
    // No second copy, no intermediate decoder-bound texture.
    ID3D11Texture2D* dxTexture_ = nullptr;
    CUgraphicsResource cuGraphicsResource_ = nullptr;

    CUdeviceptr      d_bgraLinear_ = 0;

    uint32_t frameWidth_ = 0;
    uint32_t frameHeight_ = 0;
    uint32_t codedWidth_ = 0;  // 16-pixel aligned - needed for UV plane offset
    uint32_t codedHeight_ = 0;  // 16-pixel aligned - needed for UV plane offset

    static int CUDAAPI HandleVideoSequence(void* userData, CUVIDEOFORMAT* format);
    static int CUDAAPI HandlePictureDecode(void* userData, CUVIDPICPARAMS* picParams);
    static int CUDAAPI HandlePictureDisplay(void* userData, CUVIDPARSERDISPINFO* dispInfo);
};