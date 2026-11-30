#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>

#include <vector>

#include "StudioLogo.h"
#include "resource.h"

namespace
{
    template <class T> struct ComPtr
    {
        T* p = nullptr;
        ~ComPtr() { if (p) p->Release(); }
        T** operator&() { return &p; }
        T* operator->() const { return p; }
    };

    // Zonas del logo, en milesimas de su lado
    struct Area { UINT x, y, width, height; };
    constexpr Area FULL_AREA{ 150, 140, 700, 790 };
    constexpr Area EMBLEM_AREA{ 218, 162, 580, 580 };

    // Recorta `area` y la reduce con filtro Fant a `height` pixeles de alto: el muestreador de ImGui no usa mipmaps
    ID3D11ShaderResourceView* createTexture(ID3D11Device* device, IWICImagingFactory* factory, IWICBitmapSource* source,
                                            const Area& area, UINT height)
    {
        UINT sourceWidth = 0, sourceHeight = 0;
        if (FAILED(source->GetSize(&sourceWidth, &sourceHeight))) return nullptr;
        const WICRect crop{ static_cast<INT>(area.x * sourceWidth / 1000), static_cast<INT>(area.y * sourceHeight / 1000),
                            static_cast<INT>(area.width * sourceWidth / 1000), static_cast<INT>(area.height * sourceHeight / 1000) };
        const UINT width = height * static_cast<UINT>(crop.Width) / static_cast<UINT>(crop.Height);

        ComPtr<IWICBitmapClipper> clipper;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateBitmapClipper(&clipper)) || FAILED(clipper->Initialize(source, &crop)) ||
            FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(clipper.p, width, height, WICBitmapInterpolationModeFant)) ||
            FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(scaler.p, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)))
            return nullptr;

        std::vector<BYTE> pixels(static_cast<size_t>(width) * height * 4);
        if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return nullptr;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{ pixels.data(), width * 4, 0 };
        ComPtr<ID3D11Texture2D> texture;
        ID3D11ShaderResourceView* view = nullptr;
        if (FAILED(device->CreateTexture2D(&desc, &data, &texture)) ||
            FAILED(device->CreateShaderResourceView(texture.p, nullptr, &view)))
            return nullptr;
        return view;
    }

    bool decode(ID3D11Device* device, const BYTE* bytes, DWORD size, StudioLogo& logo)
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes), size)) ||
            FAILED(factory->CreateDecoderFromStream(stream.p, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)))
            return false;
        logo.full = createTexture(device, factory.p, frame.p, FULL_AREA, 560);
        logo.emblem = createTexture(device, factory.p, frame.p, EMBLEM_AREA, 40);
        logo.fullAspect = static_cast<float>(FULL_AREA.width) / static_cast<float>(FULL_AREA.height);
        return logo.full && logo.emblem;
    }
}

bool loadStudioLogo(ID3D11Device* device, StudioLogo& logo)
{
    HMODULE module = GetModuleHandleW(nullptr);
    HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_STUDIO_LOGO), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL handle = resource ? LoadResource(module, resource) : nullptr;
    const BYTE* bytes = handle ? static_cast<const BYTE*>(LockResource(handle)) : nullptr;
    if (!device || !bytes) return false;

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool ok = decode(device, bytes, SizeofResource(module, resource), logo);
    if (SUCCEEDED(com)) CoUninitialize();
    return ok;
}

ID3D11ShaderResourceView* loadImageTexture(ID3D11Device* device, const wchar_t* path, unsigned height)
{
    if (!device) return nullptr;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ID3D11ShaderResourceView* view = nullptr;
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)))
            view = createTexture(device, factory.p, frame.p, Area{ 0, 0, 1000, 1000 }, height);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return view;
}

void releaseStudioLogo(StudioLogo& logo)
{
    if (logo.full) { logo.full->Release(); logo.full = nullptr; }
    if (logo.emblem) { logo.emblem->Release(); logo.emblem = nullptr; }
}
