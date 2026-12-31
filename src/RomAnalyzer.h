#pragma once

#include <map>
#include <string>
#include <vector>
#include <mutex>
#include <cstdint>

class TaskProgress;

struct RomHeader {
    std::string title;
    std::string gameId;
    uint32_t crc1;
    uint32_t crc2;
    std::string format; // "Big Endian (.z64)", "Little Endian (.n64)", "Byte-swapped (.v64)"
    uint64_t size;
    uint32_t entryPoint = 0x80000400;
    int cic = 0;                          // chip de arranque (6101...7102); 0 = desconocido
    uint32_t loadAddress = 0x80000400;    // direccion del segmento principal (6103 / 6106 la desplazan)
};

struct FunctionInfo {
    std::string name;
    uint32_t vramAddress;
    uint32_t size;
};

// Reubicacion de una instruccion de un overlay (tipos MIPS: 2 = palabra, 4 = salto, 5 = HI16, 6 = LO16)
struct SectionReloc { uint32_t vram = 0, target = 0, type = 0; };

// Seccion de codigo deducida de la ROM (la primera es el segmento principal)
struct CodeSection {
    uint32_t rom = 0, vram = 0, size = 0, textEnd = 0;  // textEnd: fin del codigo (vram)
    uint32_t votes = 0, secondVotes = 0;                // destinos JAL que apoyan la direccion elegida y la segunda
    bool fromLoadReference = false;                     // limites tomados de una referencia de carga del juego
    bool recompile = true;                              // false si se solapa en vram con otra seccion
    // > 0: codigo extraido de un bloque comprimido; `rom` es su posicion en la imagen ampliada. Pueden compartir
    // vram entre si: sus funciones llevan el sufijo _c<block> y el runtime elige segun lo cargado en RDRAM
    uint32_t block = 0, packedRom = 0;
    bool linked = false;  // modulo de la tabla de un programa enlazado de una vez (Electronic Arts)
    // > 0: overlay reubicable (el juego lo carga en una direccion libre y corrige sus instrucciones). `vram` es
    // la direccion con la que se enlazo; sus funciones llevan el sufijo _r<overlay>
    uint32_t overlay = 0;
    // Modulo USO de Nintendo: sus relocs no van a N64Recomp (el exportador lee de la RDRAM lo que el juego corrige)
    // y target = 0 en una reubicacion quiere decir que llama o apunta a otro modulo
    bool uso = false;
    std::vector<SectionReloc> relocs;      // las del codigo, ordenadas por direccion
    std::vector<uint32_t> entries;         // comienzos de funcion que prueban sus reubicaciones
    std::vector<uint32_t> tableTargets;    // destinos de tablas de saltos
};

// Bloque comprimido cuyo contenido parece codigo (solo informativo)
struct CompressedCode { std::string format; uint32_t rom, size, returns, vram; };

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

    // Avance y cancelacion del analisis (loadRom / scanFunctions); nullptr = sin seguimiento. Si se cancela,
    // loadRom y scanFunctions devuelven false y el analizador queda a medias
    void setTask(TaskProgress* task) { task_ = task; }
    
    // Exporta los datos a un archivo .toml. Con `task`, informa del avance (0..1) y admite cancelar
    bool exportToml(const std::string& outputPath, TaskProgress* task = nullptr) const;

    // Rangos de codigo real {vramInicio, vramFin} detectados (vacio = desconocidos).
    // Fuera de ellos las entradas del .toml son datos o alias y no merece la pena recompilarlas.
    std::vector<std::pair<uint32_t, uint32_t>> codeRanges() const;

    // Getters
    const RomHeader& getHeader() const { return header_; }
    const std::vector<FunctionInfo>& getFunctions() const { return functions_; }
    uint64_t getTotalFunctions() const { return functions_.size(); }
    const std::string& getFilePath() const { return filePath_; }
    const std::vector<CodeSection>& getSections() const { return sections_; }
    const std::vector<CompressedCode>& getCompressedCode() const { return compressed_; }
    const std::vector<std::string>& getDetectionLog() const { return detectionLog_; }

    // Establece los datos de la ROM cargada
    void setRomData(const std::vector<uint8_t>& romData) { romData_ = romData; }
    const std::vector<uint8_t>& getRomData() const { return romData_; }
    // Imagen para recompilar: la ROM y, a continuacion, los bloques de codigo descomprimidos
    const std::vector<uint8_t>& getRecompRom() const { return recompRom_.empty() ? romData_ : recompRom_; }
    bool hasCompressedSections() const { return !recompRom_.empty(); }
    // Parches de config.toml para `function` y si exportToml cambio la imagen de recompilacion (locateLowTables)
    std::string tablePatches(const std::string& function) const
    { const auto found = tablePatches_.find(function); return found != tablePatches_.end() ? found->second : std::string(); }
    bool imageChanged() const { return lowProgram_ != 0; }
    // Segmento de datos comprimido de los juegos con codigo paginado (0 / vacio si no hay): ahi estan sus tablas
    // de saltos. Las funciones de 0x7F...... ya lo encuentran en la imagen de recompilacion
    uint32_t getPagedDataVram() const { return pagedDataVram_; }
    const std::vector<uint8_t>& getPagedData() const { return pagedData_; }
    
    // Agrega un mensaje al log (thread-safe)
    void addLog(const std::string& message) {
        std::lock_guard<std::mutex> lock(logMutex_);
        logs_.push_back(message);
    }
    const std::vector<std::string>& getLogs() const { return logs_; }

private:
    void detectSections(const uint8_t* data, size_t size);
    void addCompressedSections(const uint8_t* data, size_t size, const std::vector<uint32_t>& skip);
    std::string addBootSnapshotSections(const uint8_t* data, size_t size);  // devuelve la linea de registro
    uint32_t mainVram() const;

    TaskProgress* task_ = nullptr;
    std::vector<CodeSection> sections_;
    std::vector<CompressedCode> compressed_;
    std::vector<std::string> detectionLog_;
    RomHeader header_;
    std::vector<FunctionInfo> functions_;
    std::vector<uint8_t> romData_; // Almacena los datos de la ROM cargada
    mutable std::vector<uint8_t> recompRom_; // ROM + codigo descomprimido (vacio si no hay)
    uint32_t pagedDataVram_ = 0;
    std::vector<uint8_t> pagedData_;
    void addPagedData(const uint8_t* data, size_t size);
    // El arranque descomprime el programa y lo ejecuta en direcciones virtuales bajas: la de la RAM 0 (0x00100000), o 0
    uint32_t lowProgram_ = 0;
    mutable std::map<std::string, std::string> tablePatches_;  // parches de instruccion por funcion (locateLowTables)
    struct LowFunction { size_t section; uint32_t vram, size; std::string name; };
    void locateLowTables(const std::vector<LowFunction>& functions) const;
    std::string filePath_; // Ruta del archivo cargado
    std::vector<std::string> logs_; // Mensajes de log
    std::mutex logMutex_; // Protege logs_ contra acceso concurrente de hilos

    // Helper para convertir bytes a uint32_t en diferentes endianness
    uint32_t readBE32(const uint8_t* data) const;
    uint32_t readLE32(const uint8_t* data) const;
    uint32_t readSwapped32(const uint8_t* data) const;
};

