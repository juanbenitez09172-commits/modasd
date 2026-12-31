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
        auto readSize = [&] {
            ComPtr<IMFMediaType> current;
            if (FAILED(reader->GetCurrentMediaType(video, &current))) return false;
            return SUCCEEDED(MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &srcW, &srcH)) && srcW && srcH;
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

            ComPtr<IMFMediaBuffer> buffer;
            ComPtr<IMF2DBuffer> buffer2d;
            if (failed(state, "buffer", sample->ConvertToContiguousBuffer(&buffer))) return;
            if (failed(state, "buffer2d", buffer.As(&buffer2d))) return;
            BYTE* scan = nullptr;
            LONG pitch = 0;
            if (failed(state, "bloquear", buffer2d->Lock2D(&scan, &pitch))) return;

            int w = static_cast<int>(std::min<UINT32>(srcW, 480));
            int h = std::max(1, static_cast<int>(static_cast<uint64_t>(srcH) * w / srcW));
            pixels.resize(static_cast<size_t>(w) * h * 4);
            for (int y = 0; y < h; y++) {
                BYTE const* row = scan + static_cast<ptrdiff_t>(pitch) * static_cast<ptrdiff_t>(static_cast<uint64_t>(y) * srcH / h);
                uint8_t* dst = pixels.data() + static_cast<size_t>(y) * w * 4;
                for (int x = 0; x < w; x++) {
                    BYTE const* p = row + (static_cast<uint64_t>(x) * srcW / w) * 4;
                    dst[x * 4 + 0] = p[2];
                    dst[x * 4 + 1] = p[1];
                    dst[x * 4 + 2] = p[0];
                    dst[x * 4 + 3] = 255;
                }
            }
            buffer2d->Unlock2D();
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
