// ============================================================================
// NvdecDecoder.cpp - HARDWARE COLOR CONVERSION & D3D11 INTEROP PIPELINE
// ============================================================================
#include "NvdecDecoder.h"
#include <iostream>
#include <mutex>
extern std::mutex g_D3D11Mutex;

// ============================================================================
// THE BRIDGE: C-linkage declaration for the CUDA kernel in ColorKernel.cu
// ============================================================================
extern "C" void LaunchNv12ToBgra(const uint8_t* nv12Data, uint32_t pitch, uint32_t codedHeight,
    uint8_t* bgraData, uint32_t bgraPitch, uint32_t width, uint32_t height);

NvdecDecoder::NvdecDecoder() {}

NvdecDecoder::~NvdecDecoder() {
    if (d_bgraLinear_)       cuMemFree(d_bgraLinear_);
    if (cuGraphicsResource_) cuGraphicsUnregisterResource(cuGraphicsResource_);
    if (dxTexture_)          dxTexture_->Release();
    if (decoder_)            cuvidDestroyDecoder(decoder_);
    if (parser_)             cuvidDestroyVideoParser(parser_);
    if (ctxLock_)            cuvidCtxLockDestroy(ctxLock_);
    if (cuContext_)          cuCtxDestroy(cuContext_);
}

bool NvdecDecoder::Initialize(ID3D11Device* d3dDevice) {
    d3dDevice_ = d3dDevice;
    d3dDevice_->GetImmediateContext(&d3dContext_);

    if (cuInit(0) != CUDA_SUCCESS) {
        std::cerr << "[-] FATAL: cuInit failed.\n";
        return false;
    }

    CUdevice cuDevice = 0;
    if (cuDeviceGet(&cuDevice, 0) != CUDA_SUCCESS) return false;
    if (cuCtxCreate(&cuContext_, CU_CTX_SCHED_BLOCKING_SYNC, cuDevice) != CUDA_SUCCESS) return false;
    if (cuvidCtxLockCreate(&ctxLock_, cuContext_) != CUDA_SUCCESS) return false;

    CUVIDPARSERPARAMS parserParams = {};
    parserParams.CodecType = cudaVideoCodec_H264;
    parserParams.ulMaxNumDecodeSurfaces = 8;
    parserParams.ulMaxDisplayDelay = 0;
    parserParams.ulClockRate = 90000;
    parserParams.pUserData = this;
    parserParams.pfnSequenceCallback = HandleVideoSequence;
    parserParams.pfnDecodePicture = HandlePictureDecode;
    parserParams.pfnDisplayPicture = HandlePictureDisplay;

    return (cuvidCreateVideoParser(&parser_, &parserParams) == CUDA_SUCCESS);
}

bool NvdecDecoder::DecodeFrame(const uint8_t* buffer, size_t size) {
    if (!parser_ || size == 0) return false;

    CUVIDSOURCEDATAPACKET packet = {};
    packet.payload = buffer;
    packet.payload_size = static_cast<unsigned long>(size);
    packet.flags = CUVID_PKT_ENDOFPICTURE;

    return (cuvidParseVideoData(parser_, &packet) == CUDA_SUCCESS);
}

ID3D11Texture2D* NvdecDecoder::GetRenderableTexture() {
    return dxTexture_;
}

int CUDAAPI NvdecDecoder::HandlePictureDecode(void* userData, CUVIDPICPARAMS* picParams) {
    NvdecDecoder* ctx = static_cast<NvdecDecoder*>(userData);
    cuvidDecodePicture(ctx->decoder_, picParams);
    return 1;
}

int CUDAAPI NvdecDecoder::HandleVideoSequence(void* userData, CUVIDEOFORMAT* format) {
    NvdecDecoder* ctx = static_cast<NvdecDecoder*>(userData);
    cuCtxPushCurrent(ctx->cuContext_);

    if (!ctx->decoder_) {
        CUVIDDECODECREATEINFO decodeInfo = {};
        decodeInfo.CodecType = format->codec;
        decodeInfo.ChromaFormat = format->chroma_format;
        decodeInfo.OutputFormat = cudaVideoSurfaceFormat_NV12;
        decodeInfo.bitDepthMinus8 = format->bit_depth_luma_minus8;
        decodeInfo.ulWidth = format->coded_width;
        decodeInfo.ulHeight = format->coded_height;
        decodeInfo.ulTargetWidth = format->coded_width;
        decodeInfo.ulTargetHeight = format->coded_height;

        // --- CRITICAL FIXES FOR NVDEC PIPELINE ---
        decodeInfo.ulNumDecodeSurfaces = (format->min_num_decode_surfaces > 0) ? (format->min_num_decode_surfaces + 4) : 16;
        decodeInfo.ulNumOutputSurfaces = 2; // MUST BE >= 1 for cuvidMapVideoFrame to work
        decodeInfo.ulCreationFlags = cudaVideoCreate_PreferCUVID;
        decodeInfo.vidLock = ctx->ctxLock_;

        CUresult res = cuvidCreateDecoder(&ctx->decoder_, &decodeInfo);
        if (res != CUDA_SUCCESS) {
            std::cerr << "[-] FATAL: cuvidCreateDecoder failed: " << res << "\n";
            cuCtxPopCurrent(nullptr);
            return 0;
        }
        std::cout << "[+] NVDEC Hardware Decoder Allocated Successfully.\n";
    }

    if (!ctx->dxTexture_) {
        int dispWidth = format->display_area.right - format->display_area.left;
        int dispHeight = format->display_area.bottom - format->display_area.top;

        ctx->frameWidth_ = (dispWidth > 0) ? dispWidth : format->coded_width;
        ctx->frameHeight_ = (dispHeight > 0) ? dispHeight : format->coded_height;
        ctx->codedWidth_ = format->coded_width;
        ctx->codedHeight_ = format->coded_height;

        std::cout << "[NVDEC] Surface Configured: " << ctx->frameWidth_ << "x" << ctx->frameHeight_
            << " (Coded Padded: " << ctx->codedWidth_ << "x" << ctx->codedHeight_ << ")\n";

        cuMemAlloc(&ctx->d_bgraLinear_, ctx->frameWidth_ * ctx->frameHeight_ * 4);

        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = ctx->frameWidth_;
        desc.Height = ctx->frameHeight_;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

        if (FAILED(ctx->d3dDevice_->CreateTexture2D(&desc, nullptr, &ctx->dxTexture_))) {
            std::cerr << "[-] FATAL: Failed to create D3D11 BGRA texture.\n";
            cuCtxPopCurrent(nullptr);
            return 0;
        }

        CUresult res = cuGraphicsD3D11RegisterResource(&ctx->cuGraphicsResource_, ctx->dxTexture_, CU_GRAPHICS_REGISTER_FLAGS_NONE);
        if (res != CUDA_SUCCESS) {
            std::cerr << "[-] FATAL: cuGraphicsD3D11RegisterResource failed: " << res << "\n";
            ctx->cuGraphicsResource_ = nullptr;
            cuCtxPopCurrent(nullptr);
            return 0;
        }
    }

    cuCtxPopCurrent(nullptr);
    return 1;
}

int CUDAAPI NvdecDecoder::HandlePictureDisplay(void* userData, CUVIDPARSERDISPINFO* dispInfo) {
    NvdecDecoder* ctx = static_cast<NvdecDecoder*>(userData);
    cuCtxPushCurrent(ctx->cuContext_);

    CUVIDPROCPARAMS vpp = { 0 };
    vpp.progressive_frame = dispInfo->progressive_frame;
    vpp.top_field_first = dispInfo->top_field_first;

    CUdeviceptr mappedFrame = 0;
    unsigned int pitch = 0;

    // 1. Map raw NV12 hardware decoded surface (64-bit safe)
    if (cuvidMapVideoFrame64(ctx->decoder_, dispInfo->picture_index, &mappedFrame, &pitch, &vpp) != CUDA_SUCCESS) {
        cuCtxPopCurrent(nullptr);
        return 1;
    }

    // 2. Launch NV12 -> BGRA color conversion kernel
    LaunchNv12ToBgra(
        (const uint8_t*)mappedFrame,
        pitch,
        ctx->codedHeight_,
        (uint8_t*)ctx->d_bgraLinear_,
        ctx->frameWidth_ * 4,
        ctx->frameWidth_,
        ctx->frameHeight_
    );

    // Force CUDA to finish the color math before we lock DirectX
    cuCtxSynchronize();

    // 3. Map D3D11 Texture resource and copy linear BGRA memory into D3D11 surface
    if (ctx->cuGraphicsResource_) {

        // --- THE TRAFFIC LIGHT ---
        // Lock the mutex ONLY while we are touching the DirectX texture.
        // This stops the main thread from reading it while we are writing to it.
        std::lock_guard<std::mutex> lock(g_D3D11Mutex);

        CUgraphicsResource resources[1] = { ctx->cuGraphicsResource_ };
        if (cuGraphicsMapResources(1, resources, 0) == CUDA_SUCCESS) {
            CUarray mappedArray = nullptr;
            cuGraphicsSubResourceGetMappedArray(&mappedArray, ctx->cuGraphicsResource_, 0, 0);

            if (mappedArray) {
                CUDA_MEMCPY2D m = { 0 };
                m.srcMemoryType = CU_MEMORYTYPE_DEVICE;
                m.srcDevice = ctx->d_bgraLinear_;
                m.srcPitch = ctx->frameWidth_ * 4;
                m.dstMemoryType = CU_MEMORYTYPE_ARRAY;
                m.dstArray = mappedArray;
                m.WidthInBytes = ctx->frameWidth_ * 4;
                m.Height = ctx->frameHeight_;
                cuMemcpy2D(&m);
            }

            // Flush CUDA execution and unmap exactly ONCE
            cuCtxSynchronize();
            cuGraphicsUnmapResources(1, resources, 0);
        }
        else {
            std::cout << "[-] cuGraphicsMapResources failed!\n";
        }
    }

    // 4. Release NVDEC frame back to decoder hardware pool
    cuvidUnmapVideoFrame64(ctx->decoder_, mappedFrame);
    cuCtxPopCurrent(nullptr);
    return 1;
}