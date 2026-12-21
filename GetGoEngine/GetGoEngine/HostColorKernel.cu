#include <cuda_runtime.h>

// Bypass MSVC Insiders crash
typedef unsigned char uint8_t;
typedef unsigned int uint32_t;

__global__ void BgraToNv12Kernel(const uint8_t* bgra, uint32_t bgraPitch,
                                 uint8_t* nv12, uint32_t nv12Pitch,
                                 uint32_t width, uint32_t height) {
    uint32_t x = blockIdx.x * blockDim.x + threadIdx.x;
    uint32_t y = blockIdx.y * blockDim.y + threadIdx.y;

    if (x >= width || y >= height) return;

    // NV12 Memory Layout:
    // Y plane takes up the first (width * height) bytes.
    // UV plane follows immediately after, half width, half height, interleaved U/V.
    uint8_t* yPlane = nv12;
    uint8_t* uvPlane = nv12 + (nv12Pitch * height);

    uint32_t bgraIdx = y * bgraPitch + (x * 4);
    uint8_t b = bgra[bgraIdx + 0];
    uint8_t g = bgra[bgraIdx + 1];
    uint8_t r = bgra[bgraIdx + 2];

    // Calculate Luma (Y) for every pixel
    int Y = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
    yPlane[y * nv12Pitch + x] = Y < 0 ? 0 : (Y > 255 ? 255 : Y);

    // Calculate Chroma (UV) only once per 2x2 block of pixels (NV12 Subsampling)
    if (x % 2 == 0 && y % 2 == 0) {
        int U = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
        int V = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;

        uint32_t uvIdx = (y / 2) * nv12Pitch + x;
        uvPlane[uvIdx + 0] = U < 0 ? 0 : (U > 255 ? 255 : U); // U goes first
        uvPlane[uvIdx + 1] = V < 0 ? 0 : (V > 255 ? 255 : V); // V goes second
    }
}

extern "C" void LaunchBgraToNv12(const uint8_t* bgra, uint32_t bgraPitch,
                                 uint8_t* nv12, uint32_t nv12Pitch,
                                 uint32_t width, uint32_t height) {
    dim3 block(16, 16);
    dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
    BgraToNv12Kernel<<<grid, block>>>(bgra, bgraPitch, nv12, nv12Pitch, width, height);
}