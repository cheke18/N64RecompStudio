// Trucos GameShark: lectura de archivos de codigos e interprete de los tipos 80 / 81 (escribir 8 / 16 bits) y
// D0 / D1 (solo seguir si el byte / la media palabra vale eso).
#pragma once

#include <stdint.h>

#include <string>
#include <vector>

namespace gameshark {

struct Code { uint32_t address; uint16_t value; };  // `address`: las ocho cifras (tipo y direccion)

struct Cheat {
    std::string name;  // UTF-8 apto para Java
    std::vector<Code> codes;
    bool usable = true;  // false: lleva algun tipo de codigo no admitido o un valor por elegir (????)
};

// Anade los trucos de un archivo: .cht de Project64 o RetroArch, mupencheat o texto con bloques de codigos bajo un
// titulo. En los archivos con varios juegos solo se toman las secciones de la ROM con esos CRC
void parse(const std::string& text, uint32_t crc1, uint32_t crc2, std::vector<Cheat>& out);

// Lista del juego: se carga una vez antes de arrancarlo; los interruptores se pueden cambiar desde cualquier hilo
void load(std::vector<Cheat> cheats);
int count();
const Cheat& at(int index);
bool enabled(int index);
void setEnabled(int index, bool on);
int enabledCount();

// Ejecuta los codigos de los trucos activos sobre la RDRAM (guardada con las palabras invertidas)
void apply(uint8_t* rdram);

}  // namespace gameshark
