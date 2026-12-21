cmake_minimum_required(VERSION 3.15)

# 1. REMOVE CUDA AGAIN so CMake doesn't crash on configuration
project(GetGoEngine VERSION 1.0 LANGUAGES CXX)

find_package(CUDAToolkit REQUIRED)

# Enforce C++20 Standard
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Preprocessor Definitions
add_definitions(
    -DWEBRTC_WIN -DNOMINMAX -DWIN32_LEAN_AND_MEAN 
    -D_HAS_CXX20=1 -D_CRT_SECURE_NO_WARNINGS
)

# Force the runtime to match the WebRTC static release build
if(MSVC)
  foreach(flag_var CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE CMAKE_CXX_FLAGS_MINSIZEREL CMAKE_CXX_FLAGS_RELWITHDEBINFO)
    if(${flag_var} MATCHES "/MD")
      string(REGEX REPLACE "/MD" "/MT" ${flag_var} "${${flag_var}}")
    endif()
  endforeach()
  add_compile_options(/MT /Zc:__cplusplus /permissive- /wd4068)
endif()

# =========================================================================
# THE ISOLATION SHELL (NUCLEAR OPTION)
# Explicitly nuke inherited environment variables, then run vcvars64.bat
# =========================================================================
set(VCVARS_BAT "C:/Program Files/Microsoft Visual Studio/18/Insiders/VC/Auxiliary/Build/vcvars64.bat")
find_program(NVCC_EXE nvcc PATHS "${CUDAToolkit_BIN_DIR}")

set(HOST_KERNEL_OBJ "${CMAKE_CURRENT_BINARY_DIR}/HostColorKernel.obj")

# Create a master string that sets the environment and compiles on the same line
set(CUDA_BUILD_CMD "set \"INCLUDE=\" && set \"LIB=\" && set \"LIBPATH=\" && call \"${VCVARS_BAT}\" -vcvars_ver=14.44 && \"${NVCC_EXE}\" -allow-unsupported-compiler -c \"${CMAKE_CURRENT_SOURCE_DIR}/HostColorKernel.cu\" -o \"${HOST_KERNEL_OBJ}\" -m64")

add_custom_command(
    OUTPUT ${HOST_KERNEL_OBJ}
    COMMAND cmd.exe /c "${CUDA_BUILD_CMD}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/HostColorKernel.cu"
    COMMENT "Purging Insiders environment and compiling kernel in isolated 14.44 shell..."
)
# =========================================================================

# 2. Add the compiled .obj directly to the executable target
add_executable(GetGoEngine 
    src/main.cpp 
    src/GetGoVideoEncoder.cpp 
    ${HOST_KERNEL_OBJ}
)

target_include_directories(GetGoEngine PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party/nvenc/include
    "C:/webrtc_source/src"
    "C:/webrtc_source/src/third_party/abseil-cpp"
    ${CUDAToolkit_INCLUDE_DIRS}
)

set(WEBRTC_LIB_DIR "C:/webrtc_source/src/out/Default/obj")
target_link_directories(GetGoEngine PRIVATE ${WEBRTC_LIB_DIR})

target_link_libraries(GetGoEngine PRIVATE
    webrtc
    ws2_32
    d3d11
    dxgi
    Secur32
    winmm
    iphlpapi
    msdmo
    dmoguids
    wmcodecdspuuid
    amstrmid
    strmiids
    CUDA::cuda_driver  
    CUDA::cudart       
)