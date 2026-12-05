#include "capture_win.hpp"
#include "window_capture_win.hpp"
#include "codex_window_win.hpp"
#include <roapi.h>

#include <codecapi.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <strmif.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace premote {

namespace {

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

// Convert BGRA (top-down, 4 bytes/px) to NV12 (Y plane + interleaved UV plane, BT.601 limited range)
void bgra_to_nv12(const uint8_t* bgra, int width, int height, uint8_t* nv12) {
    uint8_t* y_plane = nv12;
    uint8_t* uv_plane = nv12 + static_cast<size_t>(width) * static_cast<size_t>(height);

    for (int y = 0; y < height; ++y) {
        const uint8_t* row = bgra + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
        uint8_t* y_row = y_plane + static_cast<size_t>(y) * static_cast<size_t>(width);
        for (int x = 0; x < width; ++x) {
            int b = row[x * 4 + 0];
            int g = row[x * 4 + 1];
            int r = row[x * 4 + 2];
            int yy = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
            y_row[x] = static_cast<uint8_t>(std::clamp(yy, 16, 235));
        }
    }

    for (int y = 0; y < height; y += 2) {
        const uint8_t* r0 = bgra + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
        const uint8_t* r1 = bgra + static_cast<size_t>(y + 1) * static_cast<size_t>(width) * 4;
        uint8_t* uv_row = uv_plane + static_cast<size_t>(y / 2) * static_cast<size_t>(width);
        for (int x = 0; x < width; x += 2) {
            int b = (r0[x * 4 + 0] + r0[(x + 1) * 4 + 0] + r1[x * 4 + 0] + r1[(x + 1) * 4 + 0]) >> 2;
            int g = (r0[x * 4 + 1] + r0[(x + 1) * 4 + 1] + r1[x * 4 + 1] + r1[(x + 1) * 4 + 1]) >> 2;
            int r = (r0[x * 4 + 2] + r0[(x + 1) * 4 + 2] + r1[x * 4 + 2] + r1[(x + 1) * 4 + 2]) >> 2;
            int u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
            int v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
            uv_row[x] = static_cast<uint8_t>(std::clamp(u, 16, 240));
            uv_row[x + 1] = static_cast<uint8_t>(std::clamp(v, 16, 240));
        }
    }
}

class MfH264Encoder {
public:
    ~MfH264Encoder() { shutdown(); }

    bool init(int width, int height, uint32_t bitrate) {
        width_ = width;
        height_ = height;
        HRESULT hr = CoCreateInstance(CLSID_MSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_IMFTransform, reinterpret_cast<void**>(&mft_));
        if (FAILED(hr) || !mft_) return false;

        // Low-latency baseline config via ICodecAPI
        if (SUCCEEDED(mft_->QueryInterface(IID_ICodecAPI, reinterpret_cast<void**>(&codec_api_))) && codec_api_) {
            VARIANT v{};
            v.vt = VT_UI4; v.ulVal = eAVEncCommonRateControlMode_UnconstrainedVBR;
            codec_api_->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);

            v.vt = VT_UI4; v.ulVal = bitrate;
            codec_api_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

            v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
            codec_api_->SetValue(&CODECAPI_AVLowLatencyMode, &v);

            v.vt = VT_UI4; v.ulVal = 0; // No B-frames (zero reordering latency)
            codec_api_->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);

            v.vt = VT_UI4; v.ulVal = 90; // 3 seconds max GOP @ 30fps
            codec_api_->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
        }

        // Configure Output Type: H.264 Baseline
        IMFMediaType* out_type = nullptr;
        if (FAILED(MFCreateMediaType(&out_type))) return false;
        out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out_type->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        out_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
        MFSetAttributeSize(out_type, MF_MT_FRAME_SIZE, static_cast<UINT32>(width), static_cast<UINT32>(height));
        MFSetAttributeRatio(out_type, MF_MT_FRAME_RATE, 30, 1);
        MFSetAttributeRatio(out_type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = mft_->SetOutputType(0, out_type, 0);
        out_type->Release();
        if (FAILED(hr)) return false;

        // Configure Input Type: NV12
        IMFMediaType* in_type = nullptr;
        if (FAILED(MFCreateMediaType(&in_type))) return false;
        in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in_type, MF_MT_FRAME_SIZE, static_cast<UINT32>(width), static_cast<UINT32>(height));
        MFSetAttributeRatio(in_type, MF_MT_FRAME_RATE, 30, 1);
        MFSetAttributeRatio(in_type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = mft_->SetInputType(0, in_type, 0);
        in_type->Release();
        if (FAILED(hr)) return false;

        MFT_OUTPUT_STREAM_INFO osi{};
        if (SUCCEEDED(mft_->GetOutputStreamInfo(0, &osi))) {
            out_buf_size_ = std::max<DWORD>(osi.cbSize, 262144);
            mft_provides_samples_ = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                                    MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        }

        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }

    void set_bitrate(uint32_t bitrate) {
        if (!codec_api_) return;
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = bitrate;
        codec_api_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
    }

    bool encode_nv12(const uint8_t* nv12, size_t nv12_len, int64_t pts_100ns, bool force_keyframe,
                     Bytes& annex_b_out, bool& is_clean_point) {
        if (!mft_) return false;
        if (force_keyframe && codec_api_) {
            VARIANT v{};
            v.vt = VT_UI4;
            v.ulVal = 1;
            codec_api_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
        }

        IMFSample* in_sample = nullptr;
        IMFMediaBuffer* in_buf = nullptr;
        if (FAILED(MFCreateSample(&in_sample)) || FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(nv12_len), &in_buf))) {
            if (in_sample) in_sample->Release();
            if (in_buf) in_buf->Release();
            return false;
        }
        BYTE* dst = nullptr;
        if (SUCCEEDED(in_buf->Lock(&dst, nullptr, nullptr))) {
            std::memcpy(dst, nv12, nv12_len);
            in_buf->Unlock();
            in_buf->SetCurrentLength(static_cast<DWORD>(nv12_len));
        }
        in_sample->AddBuffer(in_buf);
        in_sample->SetSampleTime(pts_100ns);
        in_sample->SetSampleDuration(333333);
        in_buf->Release();

        HRESULT hr = mft_->ProcessInput(0, in_sample, 0);
        in_sample->Release();
        if (FAILED(hr) && hr != MF_E_NOTACCEPTING) return false;

        annex_b_out.clear();
        is_clean_point = false;

        for (int tries = 0; tries < 4; ++tries) {
            MFT_OUTPUT_DATA_BUFFER odb{};
            odb.dwStreamID = 0;
            IMFSample* alloc_sample = nullptr;
            if (!mft_provides_samples_) {
                IMFMediaBuffer* ob = nullptr;
                if (FAILED(MFCreateSample(&alloc_sample)) || FAILED(MFCreateMemoryBuffer(out_buf_size_, &ob))) {
                    if (alloc_sample) alloc_sample->Release();
                    if (ob) ob->Release();
                    break;
                }
                alloc_sample->AddBuffer(ob);
                ob->Release();
                odb.pSample = alloc_sample;
            }

            DWORD status = 0;
            hr = mft_->ProcessOutput(0, 1, &odb, &status);
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (alloc_sample) alloc_sample->Release();
                if (odb.pEvents) odb.pEvents->Release();
                IMFMediaType* nt = nullptr;
                if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &nt)) && nt) {
                    mft_->SetOutputType(0, nt, 0);
                    nt->Release();
                }
                continue;
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
                if (alloc_sample) alloc_sample->Release();
                if (odb.pEvents) odb.pEvents->Release();
                break;
            }
            if (SUCCEEDED(hr) && odb.pSample) {
                UINT32 clean = 0;
                if (SUCCEEDED(odb.pSample->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean != 0) {
                    is_clean_point = true;
                }
                IMFMediaBuffer* out_buf = nullptr;
                if (SUCCEEDED(odb.pSample->ConvertToContiguousBuffer(&out_buf)) && out_buf) {
                    BYTE* p = nullptr;
                    DWORD len = 0;
                    if (SUCCEEDED(out_buf->Lock(&p, nullptr, &len)) && p && len > 0) {
                        annex_b_out.insert(annex_b_out.end(), p, p + len);
                        out_buf->Unlock();
                    }
                    out_buf->Release();
                }
            }
            if (odb.pSample) odb.pSample->Release();
            if (odb.pEvents) odb.pEvents->Release();
            if (!annex_b_out.empty()) break;
        }
        return !annex_b_out.empty();
    }

    void shutdown() {
        if (mft_) {
            mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft_->Release();
            mft_ = nullptr;
        }
        if (codec_api_) {
            codec_api_->Release();
            codec_api_ = nullptr;
        }
    }

private:
    int width_ = 0;
    int height_ = 0;
    DWORD out_buf_size_ = 262144;
    bool mft_provides_samples_ = false;
    IMFTransform* mft_ = nullptr;
    ICodecAPI* codec_api_ = nullptr;
};

} // namespace

CaptureWin::CaptureWin(OutputCallback output, FailedCallback failed)
    : output_(std::move(output)), failed_(std::move(failed)) {}

CaptureWin::~CaptureWin() {
    stop();
}

bool CaptureWin::start(HWND hwnd, DWORD pid, const RectF& frame) {
    stop();
    if (!IsWindow(hwnd) || frame.w < 16 || frame.h < 16) return false;

    const auto [out_w, out_h] = WindowVideoGeometry::dimensions(frame.w, frame.h);

    stopped_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(mu_);
        waiting_ = false;
        force_key_ = true;
        quality_ = 0;
        motion_until_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
    }
    worker_ = std::thread([this, hwnd, pid, out_w, out_h]() { capture_loop(hwnd, pid, out_w, out_h); });
    return true;
}

void CaptureWin::stop() {
    stopped_.store(true, std::memory_order_release);
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void CaptureWin::ready() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        waiting_ = false;
    }
    cv_.notify_one();
}

void CaptureWin::interact() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        motion_until_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(550);
    }
    cv_.notify_one();
}

void CaptureWin::request_keyframe() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        force_key_ = true;
    }
    cv_.notify_one();
}

void CaptureWin::set_quality(int level) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        quality_ = std::clamp(level, 0, 2);
    }
    cv_.notify_one();
}

void CaptureWin::capture_loop(HWND hwnd, DWORD pid, int out_w, int out_h) {
    struct Runtime {
        HRESULT com = RoInitialize(RO_INIT_MULTITHREADED);
        HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        ~Runtime() { if (SUCCEEDED(mf)) MFShutdown(); if (SUCCEEDED(com)) RoUninitialize(); }
    } runtime;
    auto fail = [&] { if (!stopped_.load() && failed_) failed_(); };
    if (FAILED(runtime.com) || FAILED(runtime.mf)) { fail(); return; }

    WindowCaptureWin graphics;
    MfH264Encoder encoder;
    if (!graphics.start(hwnd) || !encoder.init(out_w, out_h, 450000)) { fail(); return; }

    struct Bitmap {
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = nullptr;
        HGDIOBJ previous = nullptr;
        void* bits = nullptr;
        BITMAPINFO info{};
        void clear() {
            if (previous) SelectObject(dc, previous);
            if (bitmap) DeleteObject(bitmap);
            bitmap = nullptr; previous = nullptr; bits = nullptr;
        }
        bool resize(int width, int height) {
            clear();
            info = {};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            if (!dc) return false;
            bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bitmap || !bits) return false;
            previous = SelectObject(dc, bitmap);
            SetStretchBltMode(dc, HALFTONE); SetBrushOrgEx(dc, 0, 0, nullptr);
            return true;
        }
        ~Bitmap() { clear(); if (dc) DeleteDC(dc); }
    } scaled;
    if (!scaled.resize(out_w, out_h)) { fail(); return; }
    size_t bgra_bytes = static_cast<size_t>(out_w) * out_h * 4;
    Bytes source, previous, nv12(static_cast<size_t>(out_w) * out_h * 3 / 2), annex_b;
    VideoPacketizer packetizer;
    uint64_t number = 0;
    int active_quality = 0;
    int source_width = 0, source_height = 0;
    const auto start = std::chrono::steady_clock::now();
    auto last_frame = start;
    auto last_change = start - std::chrono::seconds(1);
    auto last_encoded = start - std::chrono::seconds(1);

    while (!stopped_.load(std::memory_order_acquire)) {
        DWORD owner = 0;
        if (!DesktopWin::unlocked() || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
            !GetWindowThreadProcessId(hwnd, &owner) || owner != pid) { fail(); break; }
        bool need_key;
        int quality;
        {
            std::unique_lock<std::mutex> lock(mu_);
            while (!stopped_.load()) {
                const auto now = std::chrono::steady_clock::now();
                const auto interval = motion_until_ > now
                    ? std::chrono::microseconds(quality_ == 2 ? 41667 : 33333)
                    : std::chrono::microseconds(125000);
                if (!waiting_ && (force_key_ || now >= last_encoded + interval)) break;
                cv_.wait_for(lock, std::chrono::milliseconds(15));
            }
            need_key = force_key_; quality = quality_;
        }
        if (stopped_.load()) break;
        if (quality != active_quality) {
            active_quality = quality;
            encoder.set_bitrate(quality == 0 ? 450000 : 300000);
        }
        int width = 0, height = 0;
        int result = graphics.read(source, width, height);
        auto now = std::chrono::steady_clock::now();
        if (result < 0) { fail(); break; }
        if (result == 0 && need_key && !source.empty()) {
            // Reuse a static image only while the native window geometry still
            // matches it. A resized window must first produce a fresh WGC frame.
            auto bounds = DesktopWin::visible_frame_bounds(hwnd);
            if (bounds && std::fabs(bounds->w - source_width) <= 2 && std::fabs(bounds->h - source_height) <= 2) {
                width = source_width; height = source_height; result = 1;
            }
        }
        if (result == 0) {
            // Initial capture failure must reach the first-frame recovery path.
            // Once running, unchanged WGC windows need not produce new frames.
            if (number == 0 && now - last_frame > std::chrono::seconds(4)) { fail(); break; }
            Sleep(8); continue;
        }
        source_width = width; source_height = height;
        last_frame = now;
        owner = 0;
        if (!DesktopWin::unlocked() || !GetWindowThreadProcessId(hwnd, &owner) || owner != pid) { fail(); break; }
        const auto desired = WindowVideoGeometry::dimensions(width, height);
        if (desired.first != out_w || desired.second != out_h) {
            out_w = desired.first; out_h = desired.second;
            encoder.shutdown();
            if (!scaled.resize(out_w, out_h) || !encoder.init(out_w, out_h, quality == 0 ? 450000 : 300000)) { fail(); break; }
            bgra_bytes = static_cast<size_t>(out_w) * out_h * 4;
            nv12.resize(static_cast<size_t>(out_w) * out_h * 3 / 2);
            previous.clear(); packetizer = VideoPacketizer{}; need_key = true;
        }
        BITMAPINFO src = scaled.info;
        src.bmiHeader.biWidth = width; src.bmiHeader.biHeight = -height;
        int rows = StretchDIBits(scaled.dc, 0, 0, out_w, out_h, 0, 0, width, height,
                                source.data(), &src, DIB_RGB_COLORS, SRCCOPY);
        if (!rows || rows == static_cast<int>(GDI_ERROR)) { fail(); break; }
        GdiFlush();
        if (!need_key && previous.size() == bgra_bytes &&
            std::memcmp(previous.data(), scaled.bits, bgra_bytes) == 0) { Sleep(8); continue; }
        previous.resize(bgra_bytes);
        std::memcpy(previous.data(), scaled.bits, bgra_bytes);
        if (now - last_change < std::chrono::milliseconds(100)) {
            std::lock_guard<std::mutex> lock(mu_);
            motion_until_ = std::max(motion_until_, now + std::chrono::milliseconds(450));
        }
        last_change = now;
        bgra_to_nv12(previous.data(), out_w, out_h, nv12.data());
        bool clean = false;
        int64_t pts = std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count() / 100;
        if (!encoder.encode_nv12(nv12.data(), nv12.size(), pts, need_key, annex_b, clean)) { Sleep(8); continue; }
        auto packed = packetizer.pack_annex_b(number + 1, static_cast<uint16_t>(out_w),
            static_cast<uint16_t>(out_h), VideoRegion{0, 0, 1, 1}, annex_b.data(), annex_b.size(), clean);
        if (!packed) { std::lock_guard<std::mutex> lock(mu_); force_key_ = true; continue; }
        number = packed->number; last_encoded = now;
        {
            std::lock_guard<std::mutex> lock(mu_);
            force_key_ = false; waiting_ = true;
        }
        if (!DesktopWin::unlocked()) { fail(); break; }
        if (output_) output_(std::move(*packed));
    }
}

} // namespace premote
