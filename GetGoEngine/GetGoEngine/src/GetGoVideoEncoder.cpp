#include "../include/GetGoVideoEncoder.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "common_video/h264/h264_common.h"
#include <iostream>
#include <chrono>

GetGoVideoEncoder::GetGoVideoEncoder() {}

GetGoVideoEncoder::~GetGoVideoEncoder() {}

int32_t GetGoVideoEncoder::InitEncode(const webrtc::VideoCodec* codec_settings,
    const VideoEncoder::Settings& settings) {
    std::cout << "[Encoder Wrapper] WebRTC requested encoder initialization." << std::endl;
    return WEBRTC_VIDEO_CODEC_OK;
}

int32_t GetGoVideoEncoder::Encode(const webrtc::VideoFrame& frame,
    const std::vector<webrtc::VideoFrameType>* frame_types) {
    // DUMMY FUNCTION: We ignore WebRTC's software frames entirely.
    // Our hardware loop in main.cpp does the real work.
    return WEBRTC_VIDEO_CODEC_OK;
}

int32_t GetGoVideoEncoder::RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* callback) {
    // THE TROJAN HORSE: Save the network hook!
    callback_ = callback;
    std::cout << "[Encoder Wrapper] Network delivery hook established." << std::endl;
    return WEBRTC_VIDEO_CODEC_OK;
}

int32_t GetGoVideoEncoder::Release() {
    callback_ = nullptr;
    return WEBRTC_VIDEO_CODEC_OK;
}

void GetGoVideoEncoder::SetRates(const RateControlParameters& parameters) {
    // In the future, we can map this to nvFunctions.nvEncReconfigureEncoder
    // to change bitrate on the fly if the internet connection gets bad.
}

webrtc::VideoEncoder::EncoderInfo GetGoVideoEncoder::GetEncoderInfo() const {
    webrtc::VideoEncoder::EncoderInfo info;
    info.supports_native_handle = true;
    info.implementation_name = "GetGo_NVENC_Wrapper";
    info.is_hardware_accelerated = true;
    return info;
}

// ==========================================================
// CUSTOM INJECTION LOGIC
// ==========================================================
void GetGoVideoEncoder::PushHardwareFrame(uint8_t* buffer, size_t size, bool isKeyframe) {
    if (!callback_) return;

    webrtc::EncodedImage encoded_image;
    encoded_image.SetEncodedData(webrtc::EncodedImageBuffer::Create(buffer, size));
    encoded_image._encodedWidth = 1920;
    encoded_image._encodedHeight = 1080;

    // 1. THE KEYFRAME TRAP
    encoded_image._frameType = isKeyframe ?
        webrtc::VideoFrameType::kVideoFrameKey :
        webrtc::VideoFrameType::kVideoFrameDelta;

    // 2. THE TIMING TRAP (Single Declaration)
    static uint32_t rtp_timestamp = 0;
    rtp_timestamp += 90000 / 60;
    encoded_image.SetRtpTimestamp(rtp_timestamp);

    // 3. THE PACER TRAP: Real-world clock time
    int64_t capture_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count();

    // API FIX: Directly access the public member since the setter doesn't exist in this version
    encoded_image.capture_time_ms_ = capture_time_ms;

    // 4. THE FORMAT TRAP: Zero out the memory!
    webrtc::CodecSpecificInfo codec_info = {}; // <--- THE MAGIC FIX
    codec_info.codecType = webrtc::kVideoCodecH264;
    codec_info.codecSpecific.H264.packetization_mode = webrtc::H264PacketizationMode::NonInterleaved;

    // 5. FIRE THE FRAME TO THE ACTUAL WEBRTC NETWORK SOCKET!
    webrtc::EncodedImageCallback::Result result = callback_->OnEncodedImage(encoded_image, &codec_info);

    if (result.error != webrtc::EncodedImageCallback::Result::OK) {
        std::cout << "[Egress Warning] WebRTC rejected frame! Error code: " << result.error << "\n";
    }
}

