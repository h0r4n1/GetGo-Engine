#pragma once
#include "api/video_codecs/video_encoder.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "api/video/encoded_image.h" 

class GetGoVideoEncoder : public webrtc::VideoEncoder {
public:
    GetGoVideoEncoder();
    virtual ~GetGoVideoEncoder();

    int32_t InitEncode(const webrtc::VideoCodec* codec_settings, const VideoEncoder::Settings& settings) override;
    int32_t Encode(const webrtc::VideoFrame& frame, const std::vector<webrtc::VideoFrameType>* frame_types) override;
    int32_t RegisterEncodeCompleteCallback(webrtc::EncodedImageCallback* callback) override;
    int32_t Release() override;
    void SetRates(const RateControlParameters& parameters) override;
    webrtc::VideoEncoder::EncoderInfo GetEncoderInfo() const override;

    // ==========================================================
    // JUST THE DECLARATION! No body here.
    // ==========================================================
    void PushHardwareFrame(uint8_t* buffer, size_t size, bool isKeyframe);

private:
    webrtc::EncodedImageCallback* callback_ = nullptr;
};