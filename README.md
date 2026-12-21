# GetGo Engine

**GPU-accelerated, low-latency desktop streaming for Windows.**

GetGo Engine captures a Windows desktop, converts and encodes it on the GPU, sends it over a custom UDP transport and decodes it on the GPU at the other end. The CPU never touches a raw frame. A separate TCP control channel lets the receiver ask the host for a fresh keyframe as soon as it detects packet loss.

This repository is the first working prototype of the engine (host and client). Development of the full GetGo product continues in a private repository.

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![CUDA](https://img.shields.io/badge/CUDA-12.x-76B900?logo=nvidia&logoColor=white)
![Direct3D 11](https://img.shields.io/badge/Direct3D-11-0078D4?logo=windows&logoColor=white)
![Platform](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D4)

---

## Architecture

```mermaid
flowchart LR
    subgraph Host["Host · GetGoEngine"]
        A["DXGI Desktop Duplication<br/>(BGRA texture)"] --> B["CUDA ⇄ D3D11 interop"]
        B --> C["CUDA kernel<br/>BGRA → NV12"]
        C --> D["NVENC H.264<br/>P1 · ultra-low-latency"]
        D --> E["Packetiser<br/>≤ 1,200-byte UDP payloads"]
    end

    subgraph Client["Client · GetGoClient"]
        F["Frame reassembly"] --> G["NVDEC H.264"]
        G --> H["CUDA kernel<br/>NV12 → BGRA"]
        H --> I["CUDA ⇄ D3D11 interop<br/>→ swap chain"]
        F -. "incomplete frame" .-> J["Telemetry thread"]
    end

    E == "UDP :9000 · video data plane" ==> F
    J -- "TCP :9001 · keyframe request" --> D
```

The whole video path stays in GPU memory: capture, colour conversion, encode, decode and presentation are all done on the GPU.

## How it works

### Host (`GetGoEngine/GetGoEngine`)

| Stage | Implementation |
|---|---|
| Capture | DXGI Desktop Duplication (`IDXGIOutput6::DuplicateOutput`) on the primary output, at the desktop's native resolution |
| GPU interop | The captured texture is registered with CUDA (`cuGraphicsD3D11RegisterResource`) and copied into linear device memory |
| Colour conversion | Custom CUDA kernel (`HostColorKernel.cu`), BGRA → NV12 with BT.601 integer coefficients and 4:2:0 chroma subsampling |
| Encode | NVENC, loaded at runtime from `nvEncodeAPI64.dll` and driven from a CUDA context. H.264, preset P1, ultra-low-latency tuning, VBR at 12 Mbps average and 15 Mbps peak, IDR every 60 frames, SPS/PPS repeated on every IDR |
| Transport | Each encoded frame is split into UDP datagrams of at most 1,200 payload bytes, each with a packed 11-byte header |
| Control plane | A TCP listener on port 9001. When the client requests a keyframe, the next frame is encoded as an IDR |

### Client (`GetGo_Project/GetGoClient`)

| Stage | Implementation |
|---|---|
| Receive | UDP socket on port 9000 with an 8 MB receive buffer. Datagrams are reassembled into frames by sequence number and packet index |
| Loss detection | If a newer frame starts before the current one is complete, the client flags the loss and requests an IDR over TCP |
| Decode | NVDEC through the CUVID parser (`cuvidCreateVideoParser`), with display delay set to zero |
| Colour conversion | Custom CUDA kernel (`ColorKernel.cu`), NV12 → BGRA (BT.601) |
| Present | The decoded frame is written straight into a D3D11 texture through CUDA interop and presented through a DXGI swap chain. A mutex guards the texture shared between the decode and render threads |

The decoder sits behind an `IVideoDecoder` interface, so other back ends (for example a software FFmpeg decoder) can be added without changing the network or rendering code.

### Wire format

All structures are packed (`#pragma pack(1)`).

```cpp
// UDP data plane: header in front of every video datagram (11 bytes)
struct GetGoPacketHeader {
    uint32_t frame_sequence;  // increases by one per encoded frame
    uint16_t packet_index;    // position of this datagram within the frame
    uint16_t total_packets;   // datagrams that make up the frame
    uint16_t payload_size;    // bytes of H.264 data in this datagram (≤ 1,200)
    uint8_t  is_keyframe;     // 1 if the frame is an IDR
};

// TCP control plane: client → host telemetry (9 bytes)
struct GetGoTelemetry {
    uint32_t last_received_frame;
    uint16_t packets_lost;
    uint16_t current_jitter_ms;
    uint8_t  request_keyframe;  // 1 = force an IDR on the next frame
};
```

## Repository layout

```text
GetGoEngine/GetGoEngine/          Host (CMake)
├── src/main.cpp                  Capture → CUDA → NVENC → UDP loop and TCP control listener
├── src/GetGoVideoEncoder.cpp     Experimental WebRTC VideoEncoder wrapper for NVENC output
├── include/GetGoVideoEncoder.h
├── HostColorKernel.cu            BGRA → NV12 CUDA kernel
├── third_party/nvenc/include/    NVIDIA NVENC API header
└── CMakeLists.txt

GetGo_Project/GetGoClient/        Client (Visual Studio solution)
└── GetGoClient/
    ├── GetGoClient.cpp           UDP receive and reassembly, TCP telemetry, D3D11 renderer
    ├── NvdecDecoder.cpp / .h     NVDEC decoder with CUDA–D3D11 interop
    ├── IVideoDecoder.h           Decoder interface
    └── ColorKernel.cu            NV12 → BGRA CUDA kernel
```

## Requirements

- Windows 10 or 11, 64-bit
- An NVIDIA GPU with NVENC (host) and NVDEC (client), and a recent driver
- Visual Studio with the C++ desktop workload (C++20)
- CUDA Toolkit 12.x (the client project targets 12.6)
- NVIDIA Video Codec SDK, for `nvcuvid` on the client (the project was built against 13.0)
- CMake 3.15 or later (host)
- A local WebRTC build (host only, used by the experimental encoder wrapper)

## Building

> **Note:** this prototype still contains machine-specific paths. Update them for your machine before building:
> - **Host** (`CMakeLists.txt`): the `vcvars64.bat` path, and the WebRTC include and library paths (`C:/webrtc_source/...`)
> - **Client** (`GetGoClient.vcxproj`): the Video Codec SDK include and library paths

**Host**

```powershell
cd GetGoEngine/GetGoEngine
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
```

**Client**

Open `GetGo_Project/GetGoClient/GetGoClient/GetGoClient.slnx` in Visual Studio and build the **x64** configuration.

## Running

1. Start `GetGoClient.exe`. It opens the viewer window and listens on UDP port 9000.
2. Start `GetGoEngine.exe`. It captures the primary display, listens for the client's control connection on TCP port 9001 and begins streaming.
3. Type `quit` in the host console to stop the host.

In this prototype both endpoints use `127.0.0.1`, so host and client run on the same machine as a loopback test of the full GPU pipeline.

## Status and limitations

This is a research prototype, not production software.

- Endpoints are fixed to loopback, and the client window and swap chain are fixed at 1920×1080.
- NVIDIA and Windows only (NVENC, NVDEC, CUDA, Direct3D 11).
- There is no encryption or authentication on either channel.
- No audio, and no forwarding of keyboard or mouse input.

## Licence

This project has no open-source licence, and all rights are reserved. The source is published for review and reference, and no licence to use, copy or distribute it is granted. `third_party/nvenc/include/nvEncodeAPI.h` belongs to NVIDIA and is covered by the licence in its own header.

## Author

**Adi al Hourani**, [@h0r4n1](https://github.com/h0r4n1)
