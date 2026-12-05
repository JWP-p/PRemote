#include "window_capture_win.hpp"

#include <d3d11.h>
#include <dxgi.h>
#include <roapi.h>
// MinGW 14 aliases WinRT boolean and BYTE. The unused generic specializations
// otherwise collide; capture uses neither IReference<boolean> nor its IID.
#if defined(__MINGW32__)
#define ____FIReference_1_boolean_INTERFACE_DEFINED__
#endif
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <winstring.h>
#include <cstring>

namespace premote {
namespace {
namespace Capture = ABI::Windows::Graphics::Capture;
namespace Direct3D = ABI::Windows::Graphics::DirectX::Direct3D11;
namespace Graphics = ABI::Windows::Graphics;
namespace DirectX = ABI::Windows::Graphics::DirectX;

template<class T> struct Ref {
    T* p = nullptr;
    ~Ref() { reset(); }
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    T** put() { reset(); return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    void reset() { if (p) p->Release(); p = nullptr; }
};

void close_winrt(IUnknown* object) {
    if (!object) return;
    Ref<ABI::Windows::Foundation::IClosable> closable;
    if (SUCCEEDED(object->QueryInterface(__uuidof(ABI::Windows::Foundation::IClosable),
                                        reinterpret_cast<void**>(closable.put())))) closable->Close();
}

template<class T> bool factory(const wchar_t* name, Ref<T>& result) {
    HSTRING text = nullptr;
    if (FAILED(WindowsCreateString(name, static_cast<UINT32>(wcslen(name)), &text))) return false;
    HRESULT hr = RoGetActivationFactory(text, __uuidof(T), reinterpret_cast<void**>(result.put()));
    WindowsDeleteString(text);
    return SUCCEEDED(hr);
}

// Documented D3D11/WinRT interop ABI; MinGW ships the WinRT interfaces but not
// every SDK's interop convenience header.
struct DxgiAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID iid, void** object) = 0;
};
constexpr IID dxgi_access_iid = {0xa9b3d012,0x3df2,0x4ee3,{0xb8,0xd1,0x86,0x95,0xf4,0x57,0xd3,0xc1}};
} // namespace

struct WindowCaptureWin::State {
    Ref<ID3D11Device> device;
    Ref<ID3D11DeviceContext> context;
    Ref<Direct3D::IDirect3DDevice> winrt_device;
    Ref<Capture::IGraphicsCaptureItem> item;
    Ref<Capture::IDirect3D11CaptureFramePool> pool;
    Ref<Capture::IGraphicsCaptureSession> session;
    Ref<ID3D11Texture2D> staging;
    Graphics::SizeInt32 size{};
    UINT texture_width = 0, texture_height = 0;
    ~State() {
        close_winrt(session.p);
        close_winrt(pool.p);
    }
};

WindowCaptureWin::WindowCaptureWin() : state_(std::make_unique<State>()) {}
WindowCaptureWin::~WindowCaptureWin() = default;

bool WindowCaptureWin::start(HWND window) {
    auto& s = *state_;
    Ref<IGraphicsCaptureItemInterop> interop;
    if (!factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", interop) ||
        FAILED(interop->CreateForWindow(window, __uuidof(Capture::IGraphicsCaptureItem),
                                       reinterpret_cast<void**>(s.item.put()))) ||
        FAILED(s.item->get_Size(&s.size)) || s.size.Width < 32 || s.size.Height < 32) return false;

    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        s.device.put(), nullptr, s.context.put());
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        s.device.put(), nullptr, s.context.put());
    if (FAILED(hr)) return false;
    Ref<IDXGIDevice> dxgi;
    Ref<IInspectable> inspectable;
    if (FAILED(s.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgi.put())))) return false;
    using CreateDevice = HRESULT(WINAPI*)(IDXGIDevice*, IInspectable**);
    auto create = reinterpret_cast<CreateDevice>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "CreateDirect3D11DeviceFromDXGIDevice")));
    if (!create || FAILED(create(dxgi.p, inspectable.put())) ||
        FAILED(inspectable->QueryInterface(__uuidof(Direct3D::IDirect3DDevice),
                                          reinterpret_cast<void**>(s.winrt_device.put())))) return false;

    Ref<Capture::IDirect3D11CaptureFramePoolStatics2> statics;
    if (!factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", statics) ||
        FAILED(statics->CreateFreeThreaded(s.winrt_device.p, DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
                                           2, s.size, s.pool.put())) ||
        FAILED(s.pool->CreateCaptureSession(s.item.p, s.session.put()))) return false;
    Ref<Capture::IGraphicsCaptureSession2> cursor;
    if (SUCCEEDED(s.session->QueryInterface(__uuidof(Capture::IGraphicsCaptureSession2),
                                            reinterpret_cast<void**>(cursor.put())))) {
        cursor->put_IsCursorCaptureEnabled(false);
    }
    // Keep the OS capture indicator. No broad desktop access or hidden capture.
    return SUCCEEDED(s.session->StartCapture());
}

int WindowCaptureWin::read(Bytes& pixels, int& width, int& height) {
    auto& s = *state_;
    Ref<Capture::IDirect3D11CaptureFrame> frame;
    if (!s.pool || FAILED(s.pool->TryGetNextFrame(frame.put()))) return -1;
    if (!frame) return 0;
    struct FrameClose { IUnknown* frame; ~FrameClose() { close_winrt(frame); } } closer{frame.p};
    Graphics::SizeInt32 content{};
    if (FAILED(frame->get_ContentSize(&content))) return -1;
    if (content.Width < 32 || content.Height < 32 || content.Width > 8192 || content.Height > 8192) return 0;
    if (content.Width != s.size.Width || content.Height != s.size.Height) {
        close_winrt(frame.p);
        closer.frame = nullptr;
        frame.reset();
        s.size = content;
        return SUCCEEDED(s.pool->Recreate(s.winrt_device.p, DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
                                          2, s.size)) ? 0 : -1;
    }
    Ref<Direct3D::IDirect3DSurface> surface;
    Ref<DxgiAccess> access;
    Ref<ID3D11Texture2D> texture;
    if (FAILED(frame->get_Surface(surface.put())) ||
        FAILED(surface->QueryInterface(dxgi_access_iid, reinterpret_cast<void**>(access.put()))) ||
        FAILED(access->GetInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.put())))) return -1;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Width < static_cast<UINT>(content.Width) || desc.Height < static_cast<UINT>(content.Height) ||
        desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return -1;
    if (!s.staging || desc.Width != s.texture_width || desc.Height != s.texture_height) {
        s.texture_width = desc.Width; s.texture_height = desc.Height;
        desc.BindFlags = 0; desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(s.device->CreateTexture2D(&desc, nullptr, s.staging.put()))) return -1;
    }
    s.context->CopyResource(s.staging.p, texture.p);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(s.context->Map(s.staging.p, 0, D3D11_MAP_READ, 0, &mapped))) return -1;
    width = content.Width; height = content.Height;
    pixels.resize(static_cast<size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        std::memcpy(pixels.data() + static_cast<size_t>(y) * width * 4,
                    static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                    static_cast<size_t>(width) * 4);
    }
    s.context->Unmap(s.staging.p, 0);
    return 1;
}
} // namespace premote
