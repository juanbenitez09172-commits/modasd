#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// Decodifica un MP4 en bucle en un hilo aparte (Media Foundation, Windows).
class VideoPlayer {
public:
    struct State;
    explicit VideoPlayer(std::filesystem::path const& file);
    ~VideoPlayer();
    // Copia el ultimo cuadro (RGBA) si hay uno nuevo.
    bool takeFrame(std::vector<uint8_t>& out, int& width, int& height);
    // Vacio si no hubo errores al decodificar.
    std::string error();
private:
    std::shared_ptr<State> m_state;
};
