#include "h264_encoder.h"
#include <wmcodecdsp.h>
#include <mferror.h>
#include <cstring>

H264Encoder::~H264Encoder() {
    Shutdown();
}

bool H264Encoder::Init(int width, int height, int fps, int bitrateKbps) {
    Shutdown();
    m_width = width;
    m_height = height;
    m_fps = fps;
    m_forceKeyFrame = true;

    if (FAILED(MFStartup(MF_VERSION))) return false;
    m_mfStarted = true;

    HRESULT hr = CoCreateInstance(
        CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&m_encoder));
    if (FAILED(hr)) return false;

    if (SUCCEEDED(m_encoder.As(&m_codecApi))) {
        VARIANT var;
        VariantInit(&var);

        var.vt = VT_BOOL;
        var.boolVal = VARIANT_TRUE;
        m_codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &var);

        var.vt = VT_UI4;
        var.ulVal = eAVEncCommonRateControlMode_CBR;
        m_codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &var);

        var.vt = VT_UI4;
        var.ulVal = static_cast<ULONG>(bitrateKbps * 1000);
        m_codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &var);

        var.vt = VT_UI4;
        var.ulVal = static_cast<ULONG>(fps * 2);
        m_codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &var);

        var.vt = VT_UI4;
        var.ulVal = 0;
        m_codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &var);
    }

    Microsoft::WRL::ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(bitrateKbps * 1000));
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, fps, 1);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);

    hr = m_encoder->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps, 1);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

    hr = m_encoder->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) return false;

    hr = m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (FAILED(hr)) return false;
    hr = m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return SUCCEEDED(hr);
}

void H264Encoder::Shutdown() {
    if (m_encoder) {
        m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_encoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    m_codecApi.Reset();
    m_encoder.Reset();
    if (m_mfStarted) {
        MFShutdown();
        m_mfStarted = false;
    }
}

void H264Encoder::RequestKeyFrame() {
    m_forceKeyFrame = true;
}

bool H264Encoder::EncodeNV12(const std::vector<uint8_t>& nv12Data, int64_t timestamp100ns,
                             std::vector<uint8_t>& outH264, bool& outIsKeyFrame) {
    outH264.clear();
    outIsKeyFrame = false;
    if (!m_encoder) return false;

    if (m_forceKeyFrame && m_codecApi) {
        VARIANT var;
        VariantInit(&var);
        var.vt = VT_UI4;
        var.ulVal = 1;
        m_codecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &var);
        m_forceKeyFrame = false;
    }

    DWORD dataLen = static_cast<DWORD>(nv12Data.size());
    Microsoft::WRL::ComPtr<IMFMediaBuffer> inBuffer;
    if (FAILED(MFCreateMemoryBuffer(dataLen, &inBuffer))) return false;

    BYTE* dstPtr = nullptr;
    if (FAILED(inBuffer->Lock(&dstPtr, nullptr, nullptr))) return false;
    std::memcpy(dstPtr, nv12Data.data(), dataLen);
    inBuffer->Unlock();
    inBuffer->SetCurrentLength(dataLen);

    Microsoft::WRL::ComPtr<IMFSample> inSample;
    if (FAILED(MFCreateSample(&inSample))) return false;
    inSample->AddBuffer(inBuffer.Get());
    inSample->SetSampleTime(timestamp100ns);
    inSample->SetSampleDuration(10000000LL / m_fps);

    HRESULT hr = m_encoder->ProcessInput(0, inSample.Get(), 0);
    if (FAILED(hr)) return false;

    MFT_OUTPUT_STREAM_INFO streamInfo = {};
    m_encoder->GetOutputStreamInfo(0, &streamInfo);

    while (true) {
        MFT_OUTPUT_DATA_BUFFER outputData = {};
        Microsoft::WRL::ComPtr<IMFSample> outSample;
        Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuffer;

        if ((streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) == 0) {
            MFCreateSample(&outSample);
            DWORD outSize = streamInfo.cbSize > 0 ? streamInfo.cbSize : (1024 * 512);
            MFCreateMemoryBuffer(outSize, &outBuffer);
            outSample->AddBuffer(outBuffer.Get());
            outputData.pSample = outSample.Get();
        }

        DWORD status = 0;
        hr = m_encoder->ProcessOutput(0, 1, &outputData, &status);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            break;
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            Microsoft::WRL::ComPtr<IMFMediaType> newType;
            m_encoder->GetOutputAvailableType(0, 0, &newType);
            m_encoder->SetOutputType(0, newType.Get(), 0);
            continue;
        }
        if (FAILED(hr)) {
            if (outputData.pEvents) outputData.pEvents->Release();
            return false;
        }

        IMFSample* sample = outputData.pSample;
        if (sample) {
            UINT32 cleanPoint = 0;
            if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint)) && cleanPoint != 0) {
                outIsKeyFrame = true;
            }

            Microsoft::WRL::ComPtr<IMFMediaBuffer> contigBuf;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&contigBuf))) {
                BYTE* pData = nullptr;
                DWORD cbLen = 0;
                if (SUCCEEDED(contigBuf->Lock(&pData, nullptr, &cbLen)) && cbLen > 0) {
                    size_t prev = outH264.size();
                    outH264.resize(prev + cbLen);
                    std::memcpy(outH264.data() + prev, pData, cbLen);
                    contigBuf->Unlock();
                }
            }
            if ((streamInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0) {
                sample->Release();
            }
        }
        if (outputData.pEvents) outputData.pEvents->Release();
    }

    return !outH264.empty();
}
