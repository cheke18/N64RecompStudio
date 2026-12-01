// Idioma de la interfaz del Studio. El texto original es el espanol: con otro idioma se busca su traduccion al
// dibujar, asi tambien cambian al instante los avisos, estados y pasos que ya estaban en pantalla. El registro
// tecnico no se traduce.
#pragma once

#include <filesystem>
#include <string>

enum class Language { Spanish, English };

Language currentLanguage();
void setLanguage(Language language);

// studio_config.ini: linea `idioma=es` o `idioma=en`. Al guardar se conservan las demas lineas
void loadLanguage(const std::filesystem::path& config);
bool saveLanguage(const std::filesystem::path& config);

// El texto en el idioma elegido (el propio original si no hay traduccion). Valido hasta que cambie el idioma.
// Solo desde el hilo de la interfaz
const char* T(const std::string& spanish);

// Etiqueta de un control: texto traducido con un identificador que no depende del idioma
std::string L(const char* spanish);
