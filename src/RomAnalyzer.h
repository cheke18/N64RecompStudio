#pragma once

#include <string>
#include <vector>
#include <mutex>
#include <cstdint>

struct RomHeader {
    std::string title;
    std::string gameId;
    uint32_t crc1;
    uint32_t crc2;
    std::string format; // "Big Endian (.z64)", "Little Endian (.n64)", "Byte-swapped (.v64)"
    uint64_t size;
    uint32_t entryPoint = 0x80000400;
};

struct FunctionInfo {
    std::string name;
    uint32_t vramAddress;
    uint32_t size;
};

class RomAnalyzer {
public:
    RomAnalyzer();
    ~RomAnalyzer();

    // Detecta el formato de la ROM y normaliza el magic number en memoria
    bool detectFormat(uint8_t* data, size_t size);

    // Normaliza los datos de la ROM en memoria a Big Endian (.z64)
    void normalizeToBigEndian(std::vector<uint8_t>& romData);

    // Lee la cabecera normalizada
    bool readHeader(const uint8_t* data, size_t size);
    
    // Escanea funciones MIPS en la ROM
    bool scanFunctions(const uint8_t* data, size_t size);
    
    // Carga una ROM desde archivo
    bool loadRom(const std::string& filePath);
    
    // Exporta los datos a un archivo .toml
    bool exportToml(const std::string& outputPath) const;

    // Rangos de codigo real {vramInicio, vramFin} del juego, si se conocen (vacio = desconocidos).
    // Fuera de ellos las entradas del .toml son datos o alias y no merece la pena recompilarlas.
    std::vector<std::pair<uint32_t, uint32_t>> codeRanges() const;

    // Getters
    const RomHeader& getHeader() const { return header_; }
    const std::vector<FunctionInfo>& getFunctions() const { return functions_; }
    uint64_t getTotalFunctions() const { return functions_.size(); }
    const std::string& getFilePath() const { return filePath_; }

    // Establece los datos de la ROM cargada
    void setRomData(const std::vector<uint8_t>& romData) { romData_ = romData; }
    const std::vector<uint8_t>& getRomData() const { return romData_; }
    
    // Agrega un mensaje al log (thread-safe)
    void addLog(const std::string& message) {
        std::lock_guard<std::mutex> lock(logMutex_);
        logs_.push_back(message);
    }
    const std::vector<std::string>& getLogs() const { return logs_; }

private:
    RomHeader header_;
    std::vector<FunctionInfo> functions_;
    std::vector<uint8_t> romData_; // Almacena los datos de la ROM cargada
    std::string filePath_; // Ruta del archivo cargado
    std::vector<std::string> logs_; // Mensajes de log
    std::mutex logMutex_; // Protege logs_ contra acceso concurrente de hilos

    // Helper para convertir bytes a uint32_t en diferentes endianness
    uint32_t readBE32(const uint8_t* data) const;
    uint32_t readLE32(const uint8_t* data) const;
    uint32_t readSwapped32(const uint8_t* data) const;
};

