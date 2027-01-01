// Android: decodifica el MP4 en bucle con MediaCodec (NDK).
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include "video.hpp"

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
    using StatePtr = std::shared_ptr<VideoPlayer::State>;

    void fail(StatePtr const& state, std::string const& text) {
        std::lock_guard lock(state->mutex);
        state->error = "video: " + text;
    }

    // Todo lo que hay que liberar, en el orden correcto.
    struct Decoder {
        int fd = -1;
        AMediaExtractor* extractor = nullptr;
        AMediaFormat* format = nullptr;
        AMediaCodec* codec = nullptr;
        bool started = false;

        ~Decoder() {
            if (started) AMediaCodec_stop(codec);
            if (codec) AMediaCodec_delete(codec);
            if (format) AMediaFormat_delete(format);
            if (extractor) AMediaExtractor_delete(extractor);
            if (fd >= 0) close(fd);
        }
    };

    constexpr int32_t COLOR_I420 = 19;
    constexpr int32_t COLOR_NV12 = 21;
    constexpr int32_t COLOR_YV12 = 0x32315659;

    // Como vienen acomodados los cuadros que entrega el decodificador.
    struct Layout {
        int32_t color = 0;
        int32_t width = 0;
        int32_t height = 0;
        int32_t stride = 0;
        int32_t slice = 0;
        int32_t left = 0;
        int32_t top = 0;
        int32_t right = -1;
        int32_t bottom = -1;
    };

    bool readLayout(AMediaCodec* codec, Layout& layout) {
        AMediaFormat* format = AMediaCodec_getOutputFormat(codec);
        if (!format) return false;
        layout = Layout{};
        AMediaFormat_getInt32(format, "color-format", &layout.color);
        AMediaFormat_getInt32(format, "width", &layout.width);
        AMediaFormat_getInt32(format, "height", &layout.height);
        AMediaFormat_getInt32(format, "stride", &layout.stride);
        AMediaFormat_getInt32(format, "slice-height", &layout.slice);
        if (!AMediaFormat_getInt32(format, "crop-left", &layout.left)) layout.left = 0;
        if (!AMediaFormat_getInt32(format, "crop-top", &layout.top)) layout.top = 0;
        if (!AMediaFormat_getInt32(format, "crop-right", &layout.right)) layout.right = layout.width - 1;
        if (!AMediaFormat_getInt32(format, "crop-bottom", &layout.bottom)) layout.bottom = layout.height - 1;
        AMediaFormat_delete(format);
        return layout.width > 0 && layout.height > 0;
    }

    // Pasa un cuadro YUV 4:2:0 a RGBA, achicado a lo ancho.
    // Nunca lee fuera del buffer: si las cuentas no dan, devuelve false.
    bool convert(uint8_t const* data, size_t size, Layout const& layout,
        std::vector<uint8_t>& out, int& outW, int& outH) {
        size_t stride = layout.stride >= layout.width ? layout.stride : layout.width;
        size_t slice = layout.slice >= layout.height ? layout.slice : layout.height;
        if (layout.slice <= 0) {
            size_t guess = size * 2 / (stride * 3);
            if (guess > slice && guess < slice + 64) slice = guess;
        }
        int srcW = layout.right - layout.left + 1;
        int srcH = layout.bottom - layout.top + 1;
        if (layout.left < 0 || layout.top < 0 || srcW <= 0 || srcH <= 0
            || layout.right >= layout.width || layout.bottom >= layout.height) return false;

        size_t lumaSize = stride * slice;
        size_t chromaStride = stride;
        size_t chromaStep = 2;
        size_t uStart = lumaSize;
        size_t vStart = lumaSize + 1;
        if (layout.color == COLOR_I420) {
            chromaStride = stride / 2;
            chromaStep = 1;
            vStart = uStart + chromaStride * (slice / 2);
        }
        else if (layout.color == COLOR_YV12) {
            chromaStride = (stride / 2 + 15) / 16 * 16;
            chromaStep = 1;
            vStart = lumaSize;
            uStart = vStart + chromaStride * (slice / 2);
        }
        else if (layout.color != COLOR_NV12) return false;

        size_t lastChroma = (layout.bottom / 2) * chromaStride + (layout.right / 2) * chromaStep;
        size_t lastLuma = layout.bottom * stride + layout.right;
        if (lastLuma >= size || uStart + lastChroma >= size || vStart + lastChroma >= size) return false;

        // Limite por pixeles, no por ancho: un banner de 1920x242 no se achica.
        double shrink = std::min(1.0, std::sqrt(960.0 * 540.0 / (static_cast<double>(srcW) * srcH)));
        outW = std::max(1, static_cast<int>(srcW * shrink));
        outH = std::max(1, static_cast<int>(srcH * shrink));
        out.resize(static_cast<size_t>(outW) * outH * 4);
        auto clamp = [](int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); };

        for (int y = 0; y < outH; y++) {
            size_t sy = layout.top + y * srcH / outH;
            uint8_t* dst = out.data() + static_cast<size_t>(y) * outW * 4;
            for (int x = 0; x < outW; x++) {
                size_t sx = layout.left + x * srcW / outW;
                size_t chroma = (sy / 2) * chromaStride + (sx / 2) * chromaStep;
                int c = 298 * (data[sy * stride + sx] - 16) + 128;
                int d = data[uStart + chroma] - 128;
                int e = data[vStart + chroma] - 128;
                dst[x * 4 + 0] = clamp((c + 409 * e) >> 8);
                dst[x * 4 + 1] = clamp((c - 100 * d - 208 * e) >> 8);
                dst[x * 4 + 2] = clamp((c + 516 * d) >> 8);
                dst[x * 4 + 3] = 255;
            }
        }
        return true;
    }

    void decodeLoop(StatePtr state, std::filesystem::path file) {
        Decoder dec;
        dec.fd = open(file.string().c_str(), O_RDONLY);
        struct stat info{};
        if (dec.fd < 0 || fstat(dec.fd, &info) != 0) return fail(state, "no se pudo abrir");

        dec.extractor = AMediaExtractor_new();
        if (AMediaExtractor_setDataSourceFd(dec.extractor, dec.fd, 0, info.st_size) != AMEDIA_OK) {
            return fail(state, "archivo no valido");
        }

        std::string mime;
        size_t tracks = AMediaExtractor_getTrackCount(dec.extractor);
        for (size_t i = 0; i < tracks; i++) {
            auto format = AMediaExtractor_getTrackFormat(dec.extractor, i);
            char const* type = nullptr;
            if (AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &type)
                && type && std::strncmp(type, "video/", 6) == 0) {
                mime = type;
                dec.format = format;
                AMediaExtractor_selectTrack(dec.extractor, i);
                break;
            }
            AMediaFormat_delete(format);
        }
        if (!dec.format) return fail(state, "sin pista de video");

        // Sin superficie: los cuadros salen como bytes en memoria.
        AMediaFormat_setInt32(dec.format, "color-format", COLOR_NV12);
        dec.codec = AMediaCodec_createDecoderByType(mime.c_str());
        if (!dec.codec) return fail(state, "sin decodificador");
        if (AMediaCodec_configure(dec.codec, dec.format, nullptr, nullptr, 0) != AMEDIA_OK) {
            return fail(state, "configurar");
        }
        if (AMediaCodec_start(dec.codec) != AMEDIA_OK) return fail(state, "iniciar");
        dec.started = true;
        Layout layout;
        bool hasLayout = false;

        auto start = std::chrono::steady_clock::now();
        bool inputDone = false;
        int framesThisLoop = 0;
        std::vector<uint8_t> pixels;

        while (!state->stop) {
            if (!inputDone) {
                ssize_t in = AMediaCodec_dequeueInputBuffer(dec.codec, 5000);
                if (in >= 0) {
                    size_t capacity = 0;
                    uint8_t* buffer = AMediaCodec_getInputBuffer(dec.codec, in, &capacity);
                    ssize_t size = buffer ? AMediaExtractor_readSampleData(dec.extractor, buffer, capacity) : -1;
                    if (size < 0) {
                        AMediaCodec_queueInputBuffer(dec.codec, in, 0, 0, 0,
                            AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        inputDone = true;
                    }
                    else {
                        AMediaCodec_queueInputBuffer(dec.codec, in, 0, size,
                            AMediaExtractor_getSampleTime(dec.extractor), 0);
                        AMediaExtractor_advance(dec.extractor);
                    }
                }
            }

            AMediaCodecBufferInfo output{};
            ssize_t out = AMediaCodec_dequeueOutputBuffer(dec.codec, &output, 5000);
            if (out == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                hasLayout = readLayout(dec.codec, layout);
                continue;
            }
            if (out < 0) continue;

            bool end = output.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
            if (output.size > 0) {
                auto due = start + std::chrono::microseconds(output.presentationTimeUs);
                while (!state->stop && std::chrono::steady_clock::now() < due) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }

                if (!hasLayout) hasLayout = readLayout(dec.codec, layout);
                size_t capacity = 0;
                uint8_t* buffer = AMediaCodec_getOutputBuffer(dec.codec, out, &capacity);
                int w = 0, h = 0;
                bool ok = hasLayout && buffer && output.offset >= 0
                    && static_cast<size_t>(output.offset) + output.size <= capacity
                    && convert(buffer + output.offset, output.size, layout, pixels, w, h);
                AMediaCodec_releaseOutputBuffer(dec.codec, out, false);
                if (!ok) return fail(state, "formato de imagen " + std::to_string(layout.color));

                framesThisLoop++;
                std::lock_guard lock(state->mutex);
                state->frame.swap(pixels);
                state->width = w;
                state->height = h;
                state->fresh = true;
            }
            else AMediaCodec_releaseOutputBuffer(dec.codec, out, false);

            if (end) {
                if (framesThisLoop == 0) return fail(state, "sin cuadros");
                framesThisLoop = 0;
                inputDone = false;
                AMediaExtractor_seekTo(dec.extractor, 0, AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
                AMediaCodec_flush(dec.codec);
                start = std::chrono::steady_clock::now();
            }
        }
    }
}

VideoPlayer::VideoPlayer(std::filesystem::path const& file) : m_state(std::make_shared<State>()) {
    std::thread(decodeLoop, m_state, file).detach();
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
