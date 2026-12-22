#include "h264_encoder.hpp"
#include <codecapi.h>
#include <mferror.h>
#include <chrono>
#include <cstring>
#include <iostream>

using Microsoft::WRL::ComPtr;

namespace tabdisplay::host {

static bool ContainsIdrNal(const uint8_t* data, size_t len) {
    for (size_t i = 0; i + 4 < len; ++i) {
        if (data[i] == 0x00 && data[i + 1] == 0x00) {
            size_t startLen = 0;
            if (data[i + 2] == 0x01) startLen = 3;
            else if (i + 5 < len && data[i + 2] == 0x00 && data[i + 3] == 0x01) startLen = 4;
            if (startLen > 0) {
                uint8_t nalType = data[i + startLen] & 0x1F;
                if (nalType == 5) return true;
                i += startLen;
            }
        }
    }
    return false;
}

H264Encoder::~H264Encoder() {
    Shutdown();
}

bool H264Encoder::Init(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrateBps) {
    m_device = device;
    m_context = context;
    m_width = width;
    m_height = height;
    m_fps = fps;
    m_bitrate = bitrateBps;

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(m_device.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    if (!InitVideoProcessor()) {
        std::cerr << "[H264Encoder] InitVideoProcessor failed\n";
        return false;
    }
    if (!InitMft()) {
        std::cerr << "[H264Encoder] InitMft failed\n";
        return false;
    }
    return true;
}

void H264Encoder::Shutdown() {
    if (m_mft) {
        m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    m_codecApi.Reset();
    m_eventGen.Reset();
    m_mft.Reset();
    m_dxgiMgr.Reset();
    m_vpOutView.Reset();
    m_nv12Tex.Reset();
    m_vp.Reset();
    m_vpEnum.Reset();
    m_videoContext.Reset();
    m_videoDevice.Reset();
    m_context.Reset();
    m_device.Reset();
}

bool H264Encoder::InitVideoProcessor() {
    if (FAILED(m_device.As(&m_videoDevice)) || FAILED(m_context.As(&m_videoContext))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = m_width;
    desc.InputHeight = m_height;
    desc.OutputWidth = m_width;
    desc.OutputHeight = m_height;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(m_videoDevice->CreateVideoProcessorEnumerator(&desc, &m_vpEnum))) return false;
    if (FAILED(m_videoDevice->CreateVideoProcessor(m_vpEnum.Get(), 0, &m_vp))) return false;

    D3D11_TEXTURE2D_DESC nv12Desc{};
    nv12Desc.Width = m_width;
    nv12Desc.Height = m_height;
    nv12Desc.MipLevels = 1;
    nv12Desc.ArraySize = 1;
    nv12Desc.Format = DXGI_FORMAT_NV12;
    nv12Desc.SampleDesc.Count = 1;
    nv12Desc.Usage = D3D11_USAGE_DEFAULT;
    nv12Desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&nv12Desc, nullptr, &m_nv12Tex))) return false;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outViewDesc{};
    outViewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    outViewDesc.Texture2D.MipSlice = 0;
    return SUCCEEDED(m_videoDevice->CreateVideoProcessorOutputView(m_nv12Tex.Get(), m_vpEnum.Get(), &outViewDesc, &m_vpOutView));
}

bool H264Encoder::InitMft() {
    HRESULT hr = MFCreateDXGIDeviceManager(&m_resetToken, &m_dxgiMgr);
    if (FAILED(hr)) { std::cerr << "[H264Encoder] MFCreateDXGIDeviceManager hr=0x" << std::hex << hr << "\n"; return false; }
    hr = m_dxgiMgr->ResetDevice(m_device.Get(), m_resetToken);
    if (FAILED(hr)) { std::cerr << "[H264Encoder] ResetDevice hr=0x" << std::hex << hr << "\n"; return false; }

    MFT_REGISTER_TYPE_INFO inInfo{ MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO outInfo{ MFMediaType_Video, MFVideoFormat_H264 };

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &inInfo, &outInfo, &activates, &count);

    if (FAILED(hr) || count == 0) {
        hr = MFTEnumEx(
            MFT_CATEGORY_VIDEO_ENCODER,
            MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
            &inInfo, &outInfo, &activates, &count);
    }
    if (FAILED(hr) || count == 0) {
        std::cerr << "[H264Encoder] MFTEnumEx failed hr=0x" << std::hex << hr << " count=" << std::dec << count << "\n";
        return false;
    }

    // Try hardware encoders in order, preferring NVIDIA or first working MFT
    int chosen = -1;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IMFTransform> candidate;
        if (SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&candidate)))) {
            WCHAR* friendlyName = nullptr;
            UINT32 nameLen = 0;
            std::string nameUtf8;
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendlyName, &nameLen))) {
                int needed = WideCharToMultiByte(CP_UTF8, 0, friendlyName, -1, nullptr, 0, nullptr, nullptr);
                if (needed > 0) {
                    nameUtf8.resize(needed - 1);
                    WideCharToMultiByte(CP_UTF8, 0, friendlyName, -1, nameUtf8.data(), needed, nullptr, nullptr);
                }
                CoTaskMemFree(friendlyName);
            }
            if (!m_mft || nameUtf8.find("NVIDIA") != std::string::npos) {
                m_mft = candidate;
                m_encoderName = nameUtf8;
                chosen = static_cast<int>(i);
                if (nameUtf8.find("NVIDIA") != std::string::npos) break;
            }
        }
    }
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    if (chosen < 0 || !m_mft) {
        std::cerr << "[H264Encoder] No H.264 MFT could be activated (count=" << count << ")\n";
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(m_mft->GetAttributes(&attrs))) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            m_isAsync = true;
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            m_mft.As(&m_eventGen);
        }
    }

    m_mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(m_dxgiMgr.Get()));

    if (SUCCEEDED(m_mft.As(&m_codecApi))) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_CBR;
        m_codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);

        v.vt = VT_UI4;
        v.ulVal = m_bitrate;
        m_codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        m_codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);

        v.vt = VT_UI4;
        v.ulVal = 0; // No B-frames
        m_codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);

        v.vt = VT_UI4;
        v.ulVal = m_fps * 2; // Keyframe every 2 seconds
        m_codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
    }

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, m_bitrate);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, m_width, m_height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, m_fps, 1);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    hr = m_mft->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) {
        std::cerr << "[H264Encoder] SetOutputType failed hr=0x" << std::hex << hr << " name=" << m_encoderName << "\n";
        return false;
    }

    ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, m_width, m_height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, m_fps, 1);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = m_mft->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) {
        std::cerr << "[H264Encoder] SetInputType failed hr=0x" << std::hex << hr << " name=" << m_encoderName << "\n";
        return false;
    }

    ExtractAvcConfigFromOutputType();

    m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

bool H264Encoder::ExtractAvcConfigFromOutputType() {
    ComPtr<IMFMediaType> curOut;
    if (FAILED(m_mft->GetOutputCurrentType(0, &curOut))) return false;
    UINT32 blobSize = 0;
    if (SUCCEEDED(curOut->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) && blobSize > 0) {
        m_avcConfig.resize(blobSize);
        curOut->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, m_avcConfig.data(), blobSize, nullptr);
        return true;
    }
    return false;
}

void H264Encoder::RequestKeyFrame() {
    m_forceKeyFrame = true;
}

bool H264Encoder::EncodeBgraTexture(ID3D11Texture2D* bgraTex, uint64_t timestamp100ns, EncodedAccessUnit& outAu) {
    auto t0 = std::chrono::steady_clock::now();

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inViewDesc{};
    inViewDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    inViewDesc.Texture2D.MipSlice = 0;

    ComPtr<ID3D11VideoProcessorInputView> inView;
    if (FAILED(m_videoDevice->CreateVideoProcessorInputView(bgraTex, m_vpEnum.Get(), &inViewDesc, &inView))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inView.Get();
    if (FAILED(m_videoContext->VideoProcessorBlt(m_vp.Get(), m_vpOutView.Get(), 0, 1, &stream))) {
        return false;
    }

    if (m_forceKeyFrame && m_codecApi) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = 1;
        m_codecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
        m_forceKeyFrame = false;
    }

    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), m_nv12Tex.Get(), 0, FALSE, &buffer))) {
        return false;
    }

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) return false;
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(static_cast<LONGLONG>(timestamp100ns));
    sample->SetSampleDuration(static_cast<LONGLONG>(10000000ULL / m_fps));

    if (m_isAsync && m_eventGen) {
        bool inputSent = false;
        while (!inputSent) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(m_eventGen->GetEvent(0, &ev))) break;
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformNeedInput) {
                m_mft->ProcessInput(0, sample.Get(), 0);
                inputSent = true;
            } else if (met == METransformHaveOutput) {
                DrainOutput(outAu);
            }
        }
        // Wait briefly for corresponding output
        for (int tries = 0; tries < 8 && outAu.annexB.empty(); ++tries) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(m_eventGen->GetEvent(0, &ev))) break;
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformHaveOutput) {
                DrainOutput(outAu);
            } else if (met == METransformNeedInput) {
                // No more input this call
                break;
            }
        }
    } else {
        if (FAILED(m_mft->ProcessInput(0, sample.Get(), 0))) return false;
        DrainOutput(outAu);
    }

    auto t1 = std::chrono::steady_clock::now();
    outAu.encodeTimeUs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    return !outAu.annexB.empty();
}

void H264Encoder::DrainOutput(EncodedAccessUnit& outAu) {
    MFT_OUTPUT_STREAM_INFO info{};
    if (FAILED(m_mft->GetOutputStreamInfo(0, &info))) return;

    for (;;) {
        MFT_OUTPUT_DATA_BUFFER outBuf{};
        ComPtr<IMFSample> outSample;
        ComPtr<IMFMediaBuffer> outMemBuf;
        if (!(info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
            MFCreateSample(&outSample);
            MFCreateMemoryBuffer(info.cbSize > 0 ? info.cbSize : (1024 * 1024), &outMemBuf);
            outSample->AddBuffer(outMemBuf.Get());
            outBuf.pSample = outSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = m_mft->ProcessOutput(0, 1, &outBuf, &status);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            if (outBuf.pEvents) outBuf.pEvents->Release();
            break;
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            ExtractAvcConfigFromOutputType();
            if (outBuf.pEvents) outBuf.pEvents->Release();
            continue;
        }
        if (FAILED(hr)) {
            if (outBuf.pEvents) outBuf.pEvents->Release();
            break;
        }

        if (outBuf.pSample) {
            ComPtr<IMFMediaBuffer> contiguous;
            if (SUCCEEDED(outBuf.pSample->ConvertToContiguousBuffer(&contiguous))) {
                BYTE* ptr = nullptr;
                DWORD curLen = 0;
                if (SUCCEEDED(contiguous->Lock(&ptr, nullptr, &curLen)) && curLen > 0) {
                    size_t oldSize = outAu.annexB.size();
                    outAu.annexB.resize(oldSize + curLen);
                    std::memcpy(outAu.annexB.data() + oldSize, ptr, curLen);
                    if (ContainsIdrNal(ptr, curLen)) outAu.isIdr = true;
                    contiguous->Unlock();
                }
            }
            if (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) {
                outBuf.pSample->Release();
            }
        }
        if (outBuf.pEvents) outBuf.pEvents->Release();
    }
}

} // namespace tabdisplay::host
