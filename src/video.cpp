#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include "video.hpp"

using Microsoft::WRL::ComPtr;

struct VideoPlayer::State {
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::vector<uint8_t> frame;
    int width = 0;
    int height = 0;
    bool fresh = false;
    std::string error;
};

namespace {
    bool failed(std::shared_ptr<VideoPlayer::State> const& state, char const* step, HRESULT result) {
        if (SUCCEEDED(result)) return false;
        char text[96];
        std::snprintf(text, sizeof(text), "video: %s (0x%08lX)", step, static_cast<unsigned long>(result));
        std::lock_guard lock(state->mutex);
        state->error = text;
        return true;
    }

    void decodeLoop(std::shared_ptr<VideoPlayer::State> state, std::filesystem::path file) {
        ComPtr<IMFAttributes> attrs;
        if (failed(state, "atributos", MFCreateAttributes(&attrs, 1))) return;
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);

        ComPtr<IMFSourceReader> reader;
        if (failed(state, "abrir", MFCreateSourceReaderFromURL(file.wstring().c_str(), attrs.Get(), &reader))) return;

        auto const video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(video, TRUE);

        ComPtr<IMFMediaType> type;
        if (failed(state, "tipo", MFCreateMediaType(&type))) return;
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        if (failed(state, "formato", reader->SetCurrentMediaType(video, nullptr, type.Get()))) return;

        UINT32 srcW = 0, srcH = 0;
        LONG stride = 0;
        auto readSize = [&] {
            ComPtr<IMFMediaType> current;
            if (FAILED(reader->GetCurrentMediaType(video, &current))) return false;
            if (FAILED(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &srcW, &srcH)) || !srcW || !srcH) return false;
            UINT32 value = 0;
            if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &value))) {
                stride = static_cast<LONG>(static_cast<INT32>(value));
            }
            else {
                stride = -static_cast<LONG>(srcW) * 4;
            }
            return true;
        };
        if (!readSize()) return;

        auto start = std::chrono::steady_clock::now();
        std::vector<uint8_t> pixels;
        int framesThisLoop = 0;

        while (!state->stop) {
            DWORD flags = 0;
            LONGLONG time = 0;
            ComPtr<IMFSample> sample;
            if (failed(state, "leer", reader->ReadSample(video, 0, nullptr, &flags, &time, &sample))) return;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                if (!readSize()) return;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (framesThisLoop == 0) return;
                framesThisLoop = 0;
                PROPVARIANT position = {};
                position.vt = VT_I8;
                position.hVal.QuadPart = 0;
                if (FAILED(reader->SetCurrentPosition(GUID_NULL, position))) return;
                start = std::chrono::steady_clock::now();
                continue;
            }
            if (!sample) continue;

            auto due = start + std::chrono::microseconds(time / 10);
            while (!state->stop && std::chrono::steady_clock::now() < due) {
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }

            // Lock() simple: el buffer que entrega Windows no siempre es IMF2DBuffer.
            ComPtr<IMFMediaBuffer> buffer;
            if (failed(state, "buffer", sample->ConvertToContiguousBuffer(&buffer))) return;
            BYTE* data = nullptr;
            DWORD length = 0;
            if (failed(state, "bloquear", buffer->Lock(&data, nullptr, &length))) return;
            LONG pitch = stride;
            size_t rowBytes = static_cast<size_t>(pitch < 0 ? -pitch : pitch);
            if (rowBytes < static_cast<size_t>(srcW) * 4 || rowBytes * srcH > length) {
                buffer->Unlock();
                failed(state, "tamano", E_UNEXPECTED);
                return;
            }
            // Con stride negativo la imagen viene de abajo hacia arriba.
            BYTE const* scan = pitch < 0 ? data + rowBytes * (srcH - 1) : data;

            // Hasta 1280 de ancho. Si hay que achicar, promedia 4 puntos
            // por pixel para que no queden dientes.
            int w = static_cast<int>(std::min<UINT32>(srcW, 1280));
            int h = std::max(1, static_cast<int>(static_cast<uint64_t>(srcH) * w / srcW));
            pixels.resize(static_cast<size_t>(w) * h * 4);
            uint64_t halfX = srcW > static_cast<UINT32>(w) ? srcW / w / 2 + (srcW % w ? 1 : 0) : 0;
            uint64_t halfY = srcH > static_cast<UINT32>(h) ? srcH / h / 2 + (srcH % h ? 1 : 0) : 0;
            for (int y = 0; y < h; y++) {
                uint64_t sy0 = static_cast<uint64_t>(y) * srcH / h;
                uint64_t sy1 = std::min<uint64_t>(sy0 + halfY, srcH - 1);
                BYTE const* row0 = scan + static_cast<ptrdiff_t>(pitch) * static_cast<ptrdiff_t>(sy0);
                BYTE const* row1 = scan + static_cast<ptrdiff_t>(pitch) * static_cast<ptrdiff_t>(sy1);
                uint8_t* dst = pixels.data() + static_cast<size_t>(y) * w * 4;
                for (int x = 0; x < w; x++) {
                    uint64_t sx0 = static_cast<uint64_t>(x) * srcW / w;
                    uint64_t sx1 = std::min<uint64_t>(sx0 + halfX, srcW - 1);
                    BYTE const* a = row0 + sx0 * 4;
                    BYTE const* b = row0 + sx1 * 4;
                    BYTE const* c = row1 + sx0 * 4;
                    BYTE const* d = row1 + sx1 * 4;
                    for (int channel = 0; channel < 3; channel++) {
                        int from = 2 - channel;
                        dst[x * 4 + channel] = static_cast<uint8_t>((a[from] + b[from] + c[from] + d[from] + 2) / 4);
                    }
                    dst[x * 4 + 3] = 255;
                }
            }
            buffer->Unlock();
            framesThisLoop++;

            std::lock_guard lock(state->mutex);
            state->frame.swap(pixels);
            state->width = w;
            state->height = h;
            state->fresh = true;
        }
    }
}

VideoPlayer::VideoPlayer(std::filesystem::path const& file) : m_state(std::make_shared<State>()) {
    std::thread([state = m_state, file] {
        HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (!failed(state, "iniciar", MFStartup(MF_VERSION))) {
            decodeLoop(state, file);
            MFShutdown();
        }
        if (SUCCEEDED(com)) CoUninitialize();
    }).detach();
}

VideoPlayer::~VideoPlayer() {
    m_state->stop = true;
}

std::string VideoPlayer::error() {
    std::lock_guard lock(m_state->mutex);
    return m_state->error;
}

bool VideoPlayer::takeFrame(std::vector<uint8_t>& out, int& width, int& height) {
    std::lock_guard lock(m_state->mutex);
    if (!m_state->fresh) return false;
    out = m_state->frame;
    width = m_state->width;
    height = m_state->height;
    m_state->fresh = false;
    return true;
}
