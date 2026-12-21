#include <cuda_runtime.h>

// THE HACK: We are manually defining these instead of including <cstdint> 
// to prevent the MSVC 14.51 headers from crashing the NVIDIA parser.
typedef unsigned char uint8_t;
typedef unsigned int uint32_t;

__global__ void Nv12ToBgraKernel(const uint8_t* nv12Data, uint32_t pitch, uint32_t codedHeight, 
                                 uint8_t* bgraData, uint32_t bgraPitch, uint32_t width, uint32_t height) {
    uint32_t x = blockIdx.x * blockDim.x + threadIdx.x;
    uint32_t y = blockIdx.y * blockDim.y + threadIdx.y;

    if (x >= width || y >= height) return;

    const uint8_t* yPlane = nv12Data;
    const uint8_t* uvPlane = nv12Data + (pitch * codedHeight);

    uint8_t Y = yPlane[y * pitch + x];
    
    uint32_t uvX = x & ~1; 
    uint32_t uvY = y / 2;
    uint8_t U = uvPlane[uvY * pitch + uvX];
    uint8_t V = uvPlane[uvY * pitch + uvX + 1];

    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;

    int r = (298 * c           + 409 * e + 128) >> 8;
    int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
    int b = (298 * c + 516 * d           + 128) >> 8;

    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);

    uint32_t dstIdx = y * bgraPitch + (x * 4);
    bgraData[dstIdx + 0] = b;
    bgraData[dstIdx + 1] = g;
    bgraData[dstIdx + 2] = r;
    bgraData[dstIdx + 3] = 255;
}

extern "C" void LaunchNv12ToBgra(const uint8_t* nv12Data, uint32_t pitch, uint32_t codedHeight, 
                                 uint8_t* bgraData, uint32_t bgraPitch, uint32_t width, uint32_t height) {
    dim3 block(16, 16);
    dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
    Nv12ToBgraKernel<<<grid, block>>>(nv12Data, pitch, codedHeight, bgraData, bgraPitch, width, height);
}