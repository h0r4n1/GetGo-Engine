// ============================================================================
// GetGo Host Engine - ENTERPRISE DUAL-PATH ARCHITECTURE (UDP + TCP CONTROL)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <objbase.h>

#include <iostream>
#include <string>
#include <vector>
#include <memory>
#include <thread>
#include <atomic>
#include <chrono> 

#include <d3d11.h>
#include <dxgi1_6.h>
#include "nvEncodeAPI.h"

// --- NEW CUDA INCLUDES ---
#include <cuda.h>
#include <cuda_runtime.h>
#include <cuda_d3d11_interop.h>
#include <cudaD3D11.h>

#pragma comment(lib, "ws2_32.lib") 

// --- THE CUDA KERNEL BRIDGE ---
extern "C" void LaunchBgraToNv12(const uint8_t* bgra, uint32_t bgraPitch,
    uint8_t* nv12, uint32_t nv12Pitch,
    uint32_t width, uint32_t height);

#pragma pack(push, 1)
struct GetGoPacketHeader {
    uint32_t frame_sequence;
    uint16_t packet_index;
    uint16_t total_packets;
    uint16_t payload_size;
    uint8_t  is_keyframe;
};
#pragma pack(pop)

#pragma pack(push, 1)
struct GetGoTelemetry {
    uint32_t last_received_frame;
    uint16_t packets_lost;
    uint16_t current_jitter_ms;
    uint8_t  request_keyframe;
};
#pragma pack(pop)

std::atomic<bool> g_ForceIDRFrame{ false };
std::atomic<bool> g_ControlPlaneRunning{ true };

const int MAX_UDP_PAYLOAD = 1200;

#ifndef NVENCAPI
#define NVENCAPI __stdcall
#endif

typedef NVENCSTATUS(NVENCAPI* PNVENCODEAPICREATEINSTANCE)(NV_ENCODE_API_FUNCTION_LIST*);
static NV_ENCODE_API_FUNCTION_LIST nvFunctions;
void* encoderHandle = nullptr;

bool SetupNVENCInterface() {
    memset(&nvFunctions, 0, sizeof(NV_ENCODE_API_FUNCTION_LIST));
    nvFunctions.version = NV_ENCODE_API_FUNCTION_LIST_VER;

    HMODULE hModule = LoadLibraryW(L"nvEncodeAPI64.dll");
    if (!hModule) return false;

    PNVENCODEAPICREATEINSTANCE nvEncodeAPICreateInstance =
        (PNVENCODEAPICREATEINSTANCE)GetProcAddress(hModule, "NvEncodeAPICreateInstance");

    if (!nvEncodeAPICreateInstance || nvEncodeAPICreateInstance(&nvFunctions) != NV_ENC_SUCCESS) return false;
    return true;
}

// --- SHIFTED TO CUDA CONTEXT ---
bool InitializeEncoderSession(CUcontext cuContext, uint32_t width, uint32_t height) {
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS sessionParams = { NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER };
    sessionParams.device = cuContext;
    sessionParams.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    sessionParams.apiVersion = NVENCAPI_VERSION;

    if (nvFunctions.nvEncOpenEncodeSessionEx(&sessionParams, &encoderHandle) != NV_ENC_SUCCESS) return false;

    NV_ENC_INITIALIZE_PARAMS initParams = { NV_ENC_INITIALIZE_PARAMS_VER };
    initParams.encodeGUID = NV_ENC_CODEC_H264_GUID;
    initParams.encodeWidth = width;
    initParams.encodeHeight = height;
    initParams.maxEncodeWidth = width;
    initParams.maxEncodeHeight = height;
    initParams.frameRateNum = 60;
    initParams.frameRateDen = 1;
    initParams.enablePTD = 1;
    initParams.presetGUID = NV_ENC_PRESET_P1_GUID;
    initParams.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;

    NV_ENC_CONFIG encodeConfig = { NV_ENC_CONFIG_VER };
    NV_ENC_PRESET_CONFIG presetConfig = { NV_ENC_PRESET_CONFIG_VER };
    presetConfig.presetCfg = encodeConfig;

    nvFunctions.nvEncGetEncodePresetConfigEx(encoderHandle, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P1_GUID, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &presetConfig);
    encodeConfig = presetConfig.presetCfg;

    encodeConfig.encodeCodecConfig.h264Config.idrPeriod = 60;
    encodeConfig.encodeCodecConfig.h264Config.repeatSPSPPS = 1;

    encodeConfig.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    encodeConfig.rcParams.averageBitRate = 12000000;
    encodeConfig.rcParams.maxBitRate = 15000000;

    initParams.encodeConfig = &encodeConfig;

    if (nvFunctions.nvEncInitializeEncoder(encoderHandle, &initParams) != NV_ENC_SUCCESS) return false;

    std::cout << "[+] NVENC Hardware Initialized [" << width << "x" << height << " | VBR 12Mbps].\n";
    return true;
}

void ControlPlaneListener(const char* port) {
    // ... [Unchanged TCP Control Plane Code] ...
    struct addrinfo hints, * result = nullptr;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(nullptr, port, &hints, &result) != 0) return;

    SOCKET listenSocket = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (listenSocket == INVALID_SOCKET) { freeaddrinfo(result); return; }

    BOOL optVal = TRUE;
    setsockopt(listenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&optVal), sizeof(optVal));

    if (bind(listenSocket, result->ai_addr, static_cast<int>(result->ai_addrlen)) == SOCKET_ERROR) {
        closesocket(listenSocket); freeaddrinfo(result); return;
    }
    freeaddrinfo(result);
    if (listen(listenSocket, SOMAXCONN) == SOCKET_ERROR) { closesocket(listenSocket); return; }

    std::cout << "[+] Control Plane: Operational. Awaiting Client Telemetry on TCP Port " << port << "...\n";

    while (g_ControlPlaneRunning) {
        SOCKET clientSocket = accept(listenSocket, nullptr, nullptr);
        if (clientSocket == INVALID_SOCKET) continue;

        std::cout << "[+] Control Plane: Client Connected. Telemetry Active.\n";
        GetGoTelemetry telemetry;
        while (g_ControlPlaneRunning) {
            int bytesReceived = recv(clientSocket, reinterpret_cast<char*>(&telemetry), sizeof(GetGoTelemetry), MSG_WAITALL);
            if (bytesReceived == sizeof(GetGoTelemetry)) {
                if (telemetry.request_keyframe == 1) g_ForceIDRFrame.store(true, std::memory_order_release);
            }
            else break;
        }
        closesocket(clientSocket);
    }
    closesocket(listenSocket);
}

int main() {
    std::cout << "==================================================\n";
    std::cout << "[GetGo Host] Dual-Path Enterprise Engine Booting...\n";
    std::cout << "==================================================\n\n";

    std::atomic<bool> engineRunning(true);

    CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_SPEED_OVER_MEMORY);
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);

    std::thread telemetryThread(ControlPlaneListener, "9001");
    telemetryThread.detach();

    SOCKET udpSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int sndbuf = 8 * 1024 * 1024;
    setsockopt(udpSocket, SOL_SOCKET, SO_SNDBUF, (const char*)&sndbuf, sizeof(sndbuf));

    sockaddr_in clientAddr = {};
    clientAddr.sin_family = AF_INET;
    clientAddr.sin_port = htons(9000);
    inet_pton(AF_INET, "127.0.0.1", &clientAddr.sin_addr);

    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    ID3D11Device* d3dDevice = nullptr;
    ID3D11DeviceContext* d3dContext = nullptr;
    D3D_FEATURE_LEVEL featureLevel;

    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, creationFlags, nullptr, 0, D3D11_SDK_VERSION, &d3dDevice, &featureLevel, &d3dContext))) {
        return -1;
    }

    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* dxgiAdapter = nullptr;
    d3dDevice->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDevice);
    dxgiDevice->GetParent(__uuidof(IDXGIAdapter), (void**)&dxgiAdapter);
    dxgiDevice->Release();

    // --- CREATE CUDA CONTEXT FROM D3D11 ADAPTER ---
    cuInit(0);
    CUdevice cuDevice = 0;
    cuD3D11GetDevice(&cuDevice, dxgiAdapter);

    CUcontext cuContext = nullptr;
    cuCtxCreate(&cuContext, CU_CTX_SCHED_BLOCKING_SYNC, cuDevice);

    IDXGIOutput* dxgiOutput = nullptr;
    dxgiAdapter->EnumOutputs(0, &dxgiOutput);
    dxgiAdapter->Release();

    IDXGIOutput6* dxgiOutput6 = nullptr;
    dxgiOutput->QueryInterface(__uuidof(IDXGIOutput6), (void**)&dxgiOutput6);
    dxgiOutput->Release();

    IDXGIOutputDuplication* deskDupl = nullptr;
    if (FAILED(dxgiOutput6->DuplicateOutput(d3dDevice, &deskDupl))) return -1;

    std::cout << "[*] Awaiting First Physical Frame from Windows DWM...\n";

    std::thread captureThread([&]() {
        int frameCount = 0;
        static uint32_t frame_sequence_counter = 0;

        bool isEncoderInitialized = false;
        ID3D11Texture2D* nvencInputTexture = nullptr;
        NV_ENC_REGISTER_RESOURCE regRes = { NV_ENC_REGISTER_RESOURCE_VER };
        NV_ENC_CREATE_BITSTREAM_BUFFER bitstreamBuf = { NV_ENC_CREATE_BITSTREAM_BUFFER_VER };
        uint32_t trueWidth = 0;
        uint32_t trueHeight = 0;

        // --- NEW CUDA VARIABLES ---
        CUgraphicsResource cuInteropResource = nullptr;
        uint8_t* d_bgraLinear = nullptr;
        uint8_t* d_nv12Linear = nullptr;

        cuCtxPushCurrent(cuContext); // Bind CUDA to this thread

        while (engineRunning) {
            IDXGIResource* desktopResource = nullptr;
            DXGI_OUTDUPL_FRAME_INFO frameInfo = {};

            HRESULT hr = deskDupl->AcquireNextFrame(10, &frameInfo, &desktopResource);

            if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
            if (FAILED(hr)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }

            ID3D11Texture2D* desktopTexture = nullptr;
            desktopResource->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&desktopTexture);

            if (desktopTexture) {
                if (!isEncoderInitialized) {
                    D3D11_TEXTURE2D_DESC deskDesc;
                    desktopTexture->GetDesc(&deskDesc);

                    trueWidth = deskDesc.Width;
                    trueHeight = deskDesc.Height;

                    deskDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                    deskDesc.MiscFlags = 0;
                    deskDesc.Usage = D3D11_USAGE_DEFAULT;
                    deskDesc.CPUAccessFlags = 0;

                    if (FAILED(d3dDevice->CreateTexture2D(&deskDesc, nullptr, &nvencInputTexture))) { engineRunning = false; break; }

                    // 1. Hook up the D3D11 texture to CUDA
                    cuGraphicsD3D11RegisterResource(&cuInteropResource, nvencInputTexture, CU_GRAPHICS_REGISTER_FLAGS_NONE);

                    // 2. Allocate the raw memory for conversion
                    cuMemAlloc((CUdeviceptr*)&d_bgraLinear, trueWidth * trueHeight * 4);
                    cuMemAlloc((CUdeviceptr*)&d_nv12Linear, (trueWidth * trueHeight * 3) / 2); // NV12 footprint

                    // 3. Initialize NVENC in CUDA Mode
                    if (!SetupNVENCInterface() || !InitializeEncoderSession(cuContext, trueWidth, trueHeight)) {
                        engineRunning = false; break;
                    }

                    // 4. Register the pure NV12 CUDA buffer directly to NVENC
                    regRes.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
                    regRes.resourceToRegister = d_nv12Linear;
                    regRes.width = trueWidth;
                    regRes.height = trueHeight;
                    regRes.pitch = trueWidth; // NV12 Pitch matches width exactly
                    regRes.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;

                    nvFunctions.nvEncRegisterResource(encoderHandle, &regRes);
                    nvFunctions.nvEncCreateBitstreamBuffer(encoderHandle, &bitstreamBuf);

                    std::cout << "[+] Hardware Locked. NV12 Color Pipeline Cloned: " << trueWidth << "x" << trueHeight << "\n";
                    isEncoderInitialized = true;
                }

                // ==========================================================
                // THE NEW COLOR PIPELINE
                // ==========================================================

                // 1. Copy desktop to stable D3D11 texture
                d3dContext->CopyResource(nvencInputTexture, desktopTexture);
                d3dContext->Flush();

                // 2. Map D3D11 to CUDA
                CUgraphicsResource resources[1] = { cuInteropResource };
                cuGraphicsMapResources(1, resources, 0);

                CUarray mappedArray = nullptr;
                cuGraphicsSubResourceGetMappedArray(&mappedArray, cuInteropResource, 0, 0);

                // 3. Copy D3D11 Array to Linear BGRA Memory
                CUDA_MEMCPY2D m = { 0 };
                m.srcMemoryType = CU_MEMORYTYPE_ARRAY;
                m.srcArray = mappedArray;
                m.dstMemoryType = CU_MEMORYTYPE_DEVICE;
                m.dstDevice = (CUdeviceptr)d_bgraLinear;
                m.dstPitch = trueWidth * 4;
                m.WidthInBytes = trueWidth * 4;
                m.Height = trueHeight;
                cuMemcpy2D(&m);

                cuGraphicsUnmapResources(1, resources, 0);

                // 4. Run your Color Kernel (BGRA -> NV12)
                LaunchBgraToNv12(d_bgraLinear, trueWidth * 4, d_nv12Linear, trueWidth, trueWidth, trueHeight);
                cuCtxSynchronize();

                desktopTexture->Release();
            }

            desktopResource->Release();
            deskDupl->ReleaseFrame();

            // ==========================================================
            // ENCODE THE NV12 BUFFER
            // ==========================================================
            if (isEncoderInitialized) {
                NV_ENC_MAP_INPUT_RESOURCE mapRes = { NV_ENC_MAP_INPUT_RESOURCE_VER };
                mapRes.registeredResource = regRes.registeredResource;
                nvFunctions.nvEncMapInputResource(encoderHandle, &mapRes);

                NV_ENC_PIC_PARAMS picParams = { NV_ENC_PIC_PARAMS_VER };
                picParams.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
                picParams.inputBuffer = mapRes.mappedResource;
                picParams.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12; // Strictly NV12 now
                picParams.inputWidth = trueWidth;
                picParams.inputHeight = trueHeight;
                picParams.outputBitstream = bitstreamBuf.bitstreamBuffer;

                if (g_ForceIDRFrame.load(std::memory_order_acquire)) {
                    picParams.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR;
                    g_ForceIDRFrame.store(false, std::memory_order_release);
                    std::cout << "[NVENC Engine] TCP Control Plane Trigger: Forcing physical IDR Frame to repair stream.\n";
                }

                if (nvFunctions.nvEncEncodePicture(encoderHandle, &picParams) == NV_ENC_SUCCESS) {
                    NV_ENC_LOCK_BITSTREAM lockBitstream = { NV_ENC_LOCK_BITSTREAM_VER };
                    lockBitstream.outputBitstream = bitstreamBuf.bitstreamBuffer;

                    if (nvFunctions.nvEncLockBitstream(encoderHandle, &lockBitstream) == NV_ENC_SUCCESS) {
                        frame_sequence_counter++;
                        uint8_t* raw_video_data = (uint8_t*)lockBitstream.bitstreamBufferPtr;
                        size_t total_frame_bytes = lockBitstream.bitstreamSizeInBytes;
                        bool isKeyframe = (lockBitstream.pictureType == NV_ENC_PIC_TYPE_IDR);

                        uint16_t total_packets = (uint16_t)((total_frame_bytes + MAX_UDP_PAYLOAD - 1) / MAX_UDP_PAYLOAD);

                        for (uint16_t i = 0; i < total_packets; ++i) {
                            GetGoPacketHeader header;
                            header.frame_sequence = frame_sequence_counter;
                            header.packet_index = i;
                            header.total_packets = total_packets;
                            header.is_keyframe = isKeyframe ? 1 : 0;

                            size_t offset = i * MAX_UDP_PAYLOAD;
                            size_t remaining = total_frame_bytes - offset;
                            header.payload_size = (uint16_t)((remaining > MAX_UDP_PAYLOAD) ? MAX_UDP_PAYLOAD : remaining);

                            std::vector<uint8_t> packetData(sizeof(GetGoPacketHeader) + header.payload_size);
                            memcpy(packetData.data(), &header, sizeof(GetGoPacketHeader));
                            memcpy(packetData.data() + sizeof(GetGoPacketHeader), raw_video_data + offset, header.payload_size);

                            sendto(udpSocket, (const char*)packetData.data(), (int)packetData.size(), 0, (sockaddr*)&clientAddr, sizeof(clientAddr));
                        }

                        frameCount++;
                        if (frameCount % 60 == 0) {
                            std::cout << "[Telemetry] UDP Data Plane: Blasted 60 true frames." << std::endl;
                        }

                        nvFunctions.nvEncUnlockBitstream(encoderHandle, lockBitstream.outputBitstream);
                    }
                }
                nvFunctions.nvEncUnmapInputResource(encoderHandle, mapRes.mappedResource);
            }
        }

        // --- CLEANUP ALL CUDA VARIABLES ---
        if (isEncoderInitialized) {
            nvFunctions.nvEncUnregisterResource(encoderHandle, regRes.registeredResource);
            nvFunctions.nvEncDestroyBitstreamBuffer(encoderHandle, bitstreamBuf.bitstreamBuffer);
            if (nvencInputTexture) nvencInputTexture->Release();

            if (cuInteropResource) cuGraphicsUnregisterResource(cuInteropResource);
            if (d_bgraLinear) cuMemFree((CUdeviceptr)d_bgraLinear);
            if (d_nv12Linear) cuMemFree((CUdeviceptr)d_nv12Linear);
        }

        cuCtxPopCurrent(nullptr);
        });

    std::thread inputThread([&]() {
        std::string quitCmd;
        while (std::cin >> quitCmd && quitCmd != "quit");
        g_ControlPlaneRunning = false;
        engineRunning = false;
        });

    while (engineRunning) std::this_thread::sleep_for(std::chrono::milliseconds(100));

    engineRunning = false;
    g_ControlPlaneRunning = false;
    inputThread.join();
    captureThread.join();

    if (encoderHandle) nvFunctions.nvEncDestroyEncoder(encoderHandle);
    deskDupl->Release();
    dxgiOutput6->Release();
    d3dContext->Release();
    d3dDevice->Release();

    // Destroy Context last
    if (cuContext) cuCtxDestroy(cuContext);

    closesocket(udpSocket);
    WSACleanup();
    CoUninitialize();

    return 0;
}