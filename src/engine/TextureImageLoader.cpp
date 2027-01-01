#include "engine/TextureImageLoader.hpp"
#include "engine/TextureDecodeRules.hpp"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>
#include <new>
#include <stdexcept>
#include <utility>
#include <type_traits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif

namespace originalengine {
namespace {
using namespace texture_detail;

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

bool readBoundedFile(const std::filesystem::path& path, std::vector<std::uint8_t>& data,
                     std::string* error) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return fail(error, "Could not open texture");
    const auto length = input.tellg();
    if (length <= 0 || length > static_cast<std::streamoff>(maxFileBytes))
        return fail(error, "Texture file exceeds the 64 MiB limit or is empty");
    data.resize(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size())))
        return fail(error, "Could not read complete texture file");
    return true;
}

#if defined(_WIN32)
bool decodeCompressed(std::vector<std::uint8_t>& bytes, CompressedFormat format,
                      Dimensions expected, RgbaImage& result, std::string* error) {
    using Microsoft::WRL::ComPtr;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        return fail(error, "WIC COM initialization failed");
    struct ComScope {
        bool uninitialize;
        ~ComScope() { if (uninitialize) CoUninitialize(); }
    } scope{SUCCEEDED(initialized)};

    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    const CLSID& codec = format == CompressedFormat::png ? CLSID_WICPngDecoder : CLSID_WICJpegDecoder;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(factory.GetAddressOf()))) ||
        FAILED(factory->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) ||
        FAILED(CoCreateInstance(codec, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(decoder.GetAddressOf()))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, frame.GetAddressOf())))
        return fail(error, "WIC could not open PNG/JPEG image");
    UINT width = 0, height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || width != expected.width ||
        height != expected.height || !validDimensions(width, height))
        return fail(error, "WIC dimensions disagree with bounded image header");
    if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return fail(error, "WIC RGBA conversion failed");
    result.width = width;
    result.height = height;
    result.pixels.resize(static_cast<std::size_t>(width) * height * 4U);
    if (FAILED(converter->CopyPixels(nullptr, width * 4U,
            static_cast<UINT>(result.pixels.size()), result.pixels.data())))
        return fail(error, "WIC pixel decode failed");
    return true;
}
#elif defined(__APPLE__)
template <typename T> struct CfRelease {
    void operator()(T* ptr) const noexcept { if (ptr) CFRelease(ptr); }
};
template <typename T> using CfPtr = std::unique_ptr<std::remove_pointer_t<T>,
    CfRelease<std::remove_pointer_t<T>>>;

bool decodeCompressed(std::vector<std::uint8_t>& bytes, CompressedFormat format,
                      Dimensions expected, RgbaImage& result, std::string* error) {
    CfPtr<CFDataRef> data(CFDataCreateWithBytesNoCopy(kCFAllocatorDefault,
        bytes.data(), static_cast<CFIndex>(bytes.size()), kCFAllocatorNull));
    if (!data) return fail(error, "ImageIO input allocation failed");
    CfPtr<CGImageSourceRef> source(CGImageSourceCreateWithData(data.get(), nullptr));
    if (!source || CGImageSourceGetCount(source.get()) == 0)
        return fail(error, "ImageIO could not open image");
    const CFStringRef type = CGImageSourceGetType(source.get());
    const CFStringRef wanted = format == CompressedFormat::png ? CFSTR("public.png") : CFSTR("public.jpeg");
    if (!type || !CFEqual(type, wanted))
        return fail(error, "ImageIO container does not match extension");
    CfPtr<CFDictionaryRef> props(CGImageSourceCopyPropertiesAtIndex(source.get(), 0, nullptr));
    if (!props) return fail(error, "ImageIO image metadata unavailable");
    const auto dimension = [&](CFStringRef key, std::int64_t& value) {
        const auto number = static_cast<CFNumberRef>(CFDictionaryGetValue(props.get(), key));
        return number && CFGetTypeID(number) == CFNumberGetTypeID() &&
            CFNumberGetValue(number, kCFNumberSInt64Type, &value);
    };
    std::int64_t width = 0, height = 0;
    if (!dimension(kCGImagePropertyPixelWidth, width) ||
        !dimension(kCGImagePropertyPixelHeight, height) ||
        width != expected.width || height != expected.height)
        return fail(error, "ImageIO dimensions disagree with bounded image header");
    CfPtr<CGImageRef> image(CGImageSourceCreateImageAtIndex(source.get(), 0, nullptr));
    if (!image || CGImageGetWidth(image.get()) != expected.width ||
        CGImageGetHeight(image.get()) != expected.height ||
        CGImageSourceGetStatusAtIndex(source.get(), 0) != kCGImageStatusComplete)
        return fail(error, "ImageIO image decode failed or is incomplete");
    result.width = expected.width;
    result.height = expected.height;
    result.pixels.resize(static_cast<std::size_t>(result.width) * result.height * 4U);
    CfPtr<CGColorSpaceRef> colorSpace(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    if (!colorSpace) return fail(error, "ImageIO color space allocation failed");
    CfPtr<CGContextRef> context(CGBitmapContextCreate(result.pixels.data(),
        result.width, result.height, 8, static_cast<std::size_t>(result.width) * 4U,
        colorSpace.get(), static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) |
                          static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big)));
    if (!context) return fail(error, "ImageIO bitmap context allocation failed");
    CGContextSetBlendMode(context.get(), kCGBlendModeCopy);
    CGContextDrawImage(context.get(), CGRectMake(0, 0, result.width, result.height), image.get());
    // Quartz requires premultiplied RGBA; restore straight alpha for CPU use.
    for (std::size_t i = 0; i < result.pixels.size(); i += 4)
        for (std::size_t c = 0; c < 3; ++c)
            result.pixels[i+c] = unpremultiply(result.pixels[i+c], result.pixels[i+3]);
    return true;
}
#else
bool decodeCompressed(std::vector<std::uint8_t>&, CompressedFormat, Dimensions,
                      RgbaImage&, std::string* error) {
    return fail(error, "PNG/JPEG native decoding is supported on Windows and Apple platforms");
}
#endif

bool loadBmp(std::vector<std::uint8_t>& bytes, RgbaImage& result, std::string* error) {
    // Native SDL BMP reader; preflight the standard BMP dimensions before it
    // allocates a surface. Also accept the older 12-byte core header.
    if (bytes.size() < 26 || bytes[0] != 'B' || bytes[1] != 'M')
        return fail(error, "Invalid BMP header");
    const auto le16 = [&](std::size_t p) {
        return static_cast<std::uint32_t>(bytes[p]) | (static_cast<std::uint32_t>(bytes[p+1]) << 8);
    };
    const auto le32 = [&](std::size_t p) { return le16(p) | (le16(p+2) << 16); };
    const auto dib = le32(14);
    std::uint32_t width = 0, height = 0;
    if (dib == 12) { width = le16(18); height = le16(20); }
    else if (dib >= 40 && dib <= bytes.size() - 14) {
        width = le32(18);
        const auto rawHeight = le32(22);
        height = (rawHeight & 0x80000000U) ? 0U - rawHeight : rawHeight;
    }
    if (!validDimensions(width, height)) return fail(error, "BMP dimensions exceed texture limits");
    SDL_IOStream* stream = SDL_IOFromConstMem(bytes.data(), bytes.size());
    if (!stream) return fail(error, SDL_GetError());
    const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> loaded(
        SDL_LoadBMP_IO(stream, true), SDL_DestroySurface);
    if (!loaded) return fail(error, SDL_GetError());
    if (loaded->w != static_cast<int>(width) || loaded->h != static_cast<int>(height))
        return fail(error, "BMP decoded dimensions differ from header");
    const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> converted(
        SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    if (!converted || !converted->pixels || converted->pitch < static_cast<int>(width * 4U))
        return fail(error, "BMP RGBA conversion failed");
    result.width = width; result.height = height;
    result.pixels.resize(static_cast<std::size_t>(width) * height * 4U);
    for (std::size_t y = 0; y < height; ++y)
        std::copy_n(static_cast<const std::uint8_t*>(converted->pixels) +
            y * static_cast<std::size_t>(converted->pitch), static_cast<std::size_t>(width) * 4U,
            result.pixels.data() + y * width * 4U);
    return true;
}
} // namespace

bool TextureImageLoader::loadFromFile(const std::filesystem::path& path,
                                      RgbaImage& output, std::string* error) {
    try {
        std::string ext = path.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        RgbaImage decoded;
        if (ext == ".ppm" || ext == ".pnm") {
            if (!PpmImageLoader::loadFromFile(path, decoded, error)) return false;
        } else if (ext == ".bmp" || ext == ".png" || ext == ".jpg" || ext == ".jpeg") {
            std::vector<std::uint8_t> bytes;
            if (!readBoundedFile(path, bytes, error)) return false;
            if (ext == ".bmp") {
                if (!loadBmp(bytes, decoded, error)) return false;
            } else {
                const auto format = ext == ".png" ? CompressedFormat::png : CompressedFormat::jpeg;
                Dimensions expected{};
                if (!compressedDimensions(bytes, format, expected))
                    return fail(error, "Invalid image header or dimensions exceed texture limits");
                if (!decodeCompressed(bytes, format, expected, decoded, error)) return false;
            }
        } else return fail(error, "Supported texture formats: P3 PPM/PNM, BMP, PNG, JPEG");
        if (!validDimensions(decoded.width, decoded.height) || !decoded.hasValidRgba8Data())
            return fail(error, "Decoded image does not contain bounded RGBA8 data");
        for (std::size_t i = 3; i < decoded.pixels.size(); i += 4) {
            // BMP/JPEG retain opaque material semantics; PNG supplies texel opacity.
            if (ext != ".png") decoded.pixels[i] = 255;
            if (decoded.pixels[i] != 255) decoded.hasTransparency = true;
        }
        output = std::move(decoded);
        if (error) error->clear();
        return true;
    } catch (const std::bad_alloc&) {
        return fail(error, "Texture allocation failed");
    } catch (const std::length_error&) {
        return fail(error, "Texture allocation exceeds supported size");
    }
}
} // namespace originalengine
