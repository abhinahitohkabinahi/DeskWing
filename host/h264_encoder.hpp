#pragma once

#include <d3d11.h>
#include <d3d11_1.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <icodecapi.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace tabdisplay::host {

struct EncodedAccessUnit {
    std::vector<uint8_t> annexB;
    bool isIdr = false;
    uint64_t encodeTimeUs = 0;
};

class H264Encoder {
public:
    H264Encoder() = default;
    ~H264Encoder();

    bool Init(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrateBps);
    void Shutdown();

    void RequestKeyFrame();
    bool EncodeBgraTexture(ID3D11Texture2D* bgraTex, uint64_t timestamp100ns, EncodedAccessUnit& outAu);

    const std::vector<uint8_t>& AvcConfigAnnexB() const { return m_avcConfig; }
    std::string EncoderName() const { return m_encoderName; }

private:
    bool InitVideoProcessor();
    bool InitMft();
    bool ExtractAvcConfigFromOutputType();
    void DrainOutput(EncodedAccessUnit& outAu);

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> m_videoDevice;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> m_videoContext;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> m_vpEnum;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> m_vp;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_nv12Tex;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> m_vpOutView;

    Microsoft::WRL::ComPtr<IMFTransform> m_mft;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> m_eventGen;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> m_dxgiMgr;
    Microsoft::WRL::ComPtr<ICodecAPI> m_codecApi;

    uint32_t m_width = 0;
    uint32_t m_height = 0;
    uint32_t m_fps = 60;
    uint32_t m_bitrate = 30000000;
    UINT m_resetToken = 0;
    bool m_isAsync = false;
    bool m_forceKeyFrame = true;
    std::vector<uint8_t> m_avcConfig;
    std::string m_encoderName;
};

} // namespace tabdisplay::host
