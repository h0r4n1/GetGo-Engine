// ============================================================================
// GetGo Client - ENTERPRISE DUAL-PATH ARCHITECTURE (UDP DATA + TCP CONTROL)
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <d3d11.h>

#include <iostream>
#include <vector>
#include <thread>
#include <atomic>
#include <memory>

#include <d3dcompiler.h>
#pragma comment(lib, "d3dcompiler.lib")

ID3D11VertexShader* g_pVertexShader = nullptr;
ID3D11PixelShader* g_pPixelShader = nullptr;
ID3D11SamplerState* g_pLinearSampler = nullptr;

#include "IVideoDecoder.h"
#include "NvdecDecoder.h"
#include <mutex>
std::mutex g_D3D11Mutex; // Global lock for graphics interop

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "d3d11.lib")

#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)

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

std::atomic<bool> g_NetworkFailureDetected{ false };

const int MAX_UDP_PAYLOAD = 1200;

class FfmpegDecoder : public IVideoDecoder {
public:
    bool Initialize(ID3D11Device* d3dDevice) override { return false; }
    bool DecodeFrame(const uint8_t* buffer, size_t size) override { return false; }
    ID3D11Texture2D* GetRenderableTexture() override { return nullptr; }
};

std::unique_ptr<IVideoDecoder> CreateBestDecoder(ID3D11Device* d3dDevice) {
    auto nvdec = std::make_unique<NvdecDecoder>();
    if (nvdec->Initialize(d3dDevice)) {
        std::cout << "[+] Hardware Layer: NVDEC (CUDA) Decoder Online. Max Performance.\n";
        return nvdec;
    }
    return nullptr;
}

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_DESTROY || uMsg == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(hwnd, uMsg, wParam, lParam);
}

class DirectXRenderer {
private:
    HWND                 hwnd_ = nullptr;
    IDXGISwapChain* swapChain_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11Device* device_ = nullptr;

public:
    ~DirectXRenderer() {
        if (swapChain_) swapChain_->Release();
        if (hwnd_)      DestroyWindow(hwnd_);
    }

    bool Initialize(ID3D11Device* device, ID3D11DeviceContext* context) {
        device_ = device;
        context_ = context;

        WNDCLASSA wc = { 0 };
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.lpszClassName = "GetGoClientWindow";
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);

        RegisterClassA(&wc);

        hwnd_ = CreateWindowA(wc.lpszClassName, "GetGo Ultra-Low Latency Stream [RGBA Pipeline]",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            CW_USEDEFAULT, CW_USEDEFAULT, 1920, 1080,
            nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd_) return false;

        DXGI_SWAP_CHAIN_DESC sd = {};
        sd.BufferCount = 2;
        sd.BufferDesc.Width = 1920;
        sd.BufferDesc.Height = 1080;
        sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; // Standard BGRA
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd_;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        IDXGIDevice* dxgiDevice = nullptr;
        IDXGIAdapter* dxgiAdapter = nullptr;
        IDXGIFactory* dxgiFactory = nullptr;
        device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDevice);
        dxgiDevice->GetParent(__uuidof(IDXGIAdapter), (void**)&dxgiAdapter);
        dxgiAdapter->GetParent(__uuidof(IDXGIFactory), (void**)&dxgiFactory);
        dxgiFactory->CreateSwapChain(device, &sd, &swapChain_);

        dxgiFactory->Release(); dxgiAdapter->Release(); dxgiDevice->Release();

        std::cout << "[+] Graphics Layer: Simplified BGRA Pipeline Bound.\n";
        return true;
    }

    // ========================================================================
    // Present() - No Shaders. Just a direct memory copy to the backbuffer.
    // ========================================================================
    void Present(ID3D11Texture2D* pRGBATexture) {
        if (!pRGBATexture || !swapChain_ || !context_) return;

        ID3D11Texture2D* pBackBuffer = nullptr;
        if (SUCCEEDED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&pBackBuffer))) {

            // 1. Create a Render Target View to allow screen clearing
            ID3D11RenderTargetView* rtv = nullptr;
            device_->CreateRenderTargetView(pBackBuffer, nullptr, &rtv);

            if (rtv) {
                // 2. Force the screen to turn YELLOW
                float clearColor[4] = { 1.0f, 1.0f, 0.0f, 1.0f }; // RGBA Yellow
                context_->ClearRenderTargetView(rtv, clearColor);
                rtv->Release();
            }

            // 3. Attempt to copy the CUDA texture over the Yellow background
            context_->CopyResource(pBackBuffer, pRGBATexture);
            pBackBuffer->Release();

            // 4. Fire it to the monitor
            swapChain_->Present(0, 0);
        }
    }
};

int main() {
    std::cout << "==================================================\n";
    std::cout << "[GetGo Client] Dual-Path Receiver Booting...\n";
    std::cout << "==================================================\n\n";

    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) return -1;

    ID3D11Device* d3dDevice = nullptr;
    ID3D11DeviceContext* d3dContext = nullptr;
    D3D_FEATURE_LEVEL    featureLevel;

    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        creationFlags, nullptr, 0, D3D11_SDK_VERSION,
        &d3dDevice, &featureLevel, &d3dContext))) {
        std::cerr << "[-] FATAL: D3D11CreateDevice failed.\n";
        return -1;
    }

    std::unique_ptr<IVideoDecoder> active_decoder = CreateBestDecoder(d3dDevice);
    DirectXRenderer renderer;
    renderer.Initialize(d3dDevice, d3dContext);

    std::atomic<bool> engineRunning(true);

    // ========================================================================
    // TCP CONTROL PLANE UPLINK
    // ========================================================================
    std::thread telemetryThread([&]() {
        SOCKET      tcpSocket = INVALID_SOCKET;
        sockaddr_in hostTcpAddr = {};
        hostTcpAddr.sin_family = AF_INET;
        hostTcpAddr.sin_port = htons(9001);
        inet_pton(AF_INET, "127.0.0.1", &hostTcpAddr.sin_addr);

        while (engineRunning && tcpSocket == INVALID_SOCKET) {
            tcpSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (connect(tcpSocket, (sockaddr*)&hostTcpAddr, sizeof(hostTcpAddr)) == SOCKET_ERROR) {
                closesocket(tcpSocket);
                tcpSocket = INVALID_SOCKET;
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        }
        if (tcpSocket != INVALID_SOCKET) {
            std::cout << "[+] Control Plane: TCP Uplink Established with Host.\n";
            while (engineRunning) {
                GetGoTelemetry report = { 0 };
                if (g_NetworkFailureDetected.load()) {
                    report.request_keyframe = 1;
                    g_NetworkFailureDetected.store(false);
                    std::cout << "[Telemetry] Visual Corruption Detected! Firing IDR Reset Command to Host...\n";
                }
                send(tcpSocket, (const char*)&report, sizeof(GetGoTelemetry), 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            closesocket(tcpSocket);
        }
        });
    telemetryThread.detach();

    // ========================================================================
    // UDP DATA PLANE
    // ========================================================================
    SOCKET udpSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    BOOL  bNewBehavior = FALSE;
    DWORD dwBytesReturned = 0;
    WSAIoctl(udpSocket, SIO_UDP_CONNRESET, &bNewBehavior, sizeof(bNewBehavior),
        NULL, 0, &dwBytesReturned, NULL, NULL);

    sockaddr_in serverAddr = {};
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(9000);
    serverAddr.sin_addr.s_addr = INADDR_ANY;

    int rcvbuf = 8 * 1024 * 1024;
    setsockopt(udpSocket, SOL_SOCKET, SO_RCVBUF, (const char*)&rcvbuf, sizeof(rcvbuf));
    bind(udpSocket, (sockaddr*)&serverAddr, sizeof(serverAddr));

    std::cout << "[+] Network Layer: UDP Socket listening on Port 9000.\n"
        "[*] Waiting for incoming Host stream...\n\n";

    std::thread receiveThread([&]() {
        char        recv_buffer[2048];
        sockaddr_in senderAddr;

        bool     is_first_frame = true;
        uint32_t current_frame_sequence = 0;
        uint16_t packets_received = 0;
        uint16_t expected_total_packets = 0;
        uint32_t exact_frame_bytes = 0;
        int      frames_completed = 0;
        std::vector<uint8_t> frame_assembly_buffer;

        while (engineRunning) {
            int senderAddrSize = sizeof(senderAddr);
            int bytes_received = recvfrom(udpSocket, recv_buffer, sizeof(recv_buffer),
                0, (sockaddr*)&senderAddr, &senderAddrSize);

            if (bytes_received > 0 &&
                static_cast<size_t>(bytes_received) >= sizeof(GetGoPacketHeader))
            {
                GetGoPacketHeader* header = (GetGoPacketHeader*)recv_buffer;

                if (is_first_frame || header->frame_sequence > current_frame_sequence) {
                    if (!is_first_frame && packets_received < expected_total_packets)
                        g_NetworkFailureDetected.store(true);

                    current_frame_sequence = header->frame_sequence;
                    is_first_frame = false;
                    packets_received = 0;
                    expected_total_packets = header->total_packets;
                    exact_frame_bytes = 0;
                    frame_assembly_buffer.resize(expected_total_packets * MAX_UDP_PAYLOAD);
                }

                if (header->frame_sequence == current_frame_sequence) {
                    size_t memory_offset = header->packet_index * MAX_UDP_PAYLOAD;
                    if (memory_offset + header->payload_size <= frame_assembly_buffer.size()) {
                        memcpy(frame_assembly_buffer.data() + memory_offset,
                            recv_buffer + sizeof(GetGoPacketHeader),
                            header->payload_size);
                        packets_received++;
                        exact_frame_bytes += header->payload_size;

                        if (packets_received == expected_total_packets) {
                            frames_completed++;
                            if (active_decoder) {
                                if (active_decoder->DecodeFrame(
                                    frame_assembly_buffer.data(), exact_frame_bytes)) {
                                    ID3D11Texture2D* final_image =
                                        active_decoder->GetRenderableTexture();
                               
                                }
                            }
                            if (frames_completed % 60 == 0)
                                std::cout << "[GetGo Client] Success! Rendered 60 frames natively.\n";
                        }
                    }
                }
            }
        }
        });

    // ========================================================================
    // Non-blocking Win32 message pump
    // ========================================================================
    MSG msg = {};
    while (engineRunning) {
        // Handle Windows events so the window doesn't freeze
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { engineRunning = false; break; }
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        // PULL from the decoder and PRESENT on the safe Main Thread
 // PULL from the decoder and PRESENT on the safe Main Thread
        if (active_decoder) {
            ID3D11Texture2D* final_image = active_decoder->GetRenderableTexture();
            if (final_image) {
                std::lock_guard<std::mutex> lock(g_D3D11Mutex); // <-- Locks D3D11
                renderer.Present(final_image);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    engineRunning = false;
    closesocket(udpSocket);
    receiveThread.join();

    if (d3dContext) d3dContext->Release();
    if (d3dDevice)  d3dDevice->Release();
    WSACleanup();
    return 0;
}