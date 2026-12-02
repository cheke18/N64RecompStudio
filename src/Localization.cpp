#include "Localization.h"

#include <algorithm>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace {

struct Entry { const char* es; const char* en; };

// `{}` marca una parte variable; en la traduccion salen en el mismo orden y tambien se traducen
const Entry kEnglish[] = {
    // ---- Cabecera, pasos y panel izquierdo ----
    { "| MIPS Static Recompiler & Port Builder", "| MIPS Static Recompiler & Port Builder" },
    { "PASOS", "STEPS" },
    { "1. Seleccionar ROM (.z64 / .n64 / .v64)", "1. Select ROM (.z64 / .n64 / .v64)" },
    { "Ninguna ROM seleccionada", "No ROM selected" },
    { "2. Mods (opcional): márcalos en la pestaña Resumen.", "2. Mods (optional): tick them in the Summary tab." },
    { "3. Recompilar ROM a Código C", "3. Recompile ROM to C code" },
    { "4. Exportar Proyecto Android NDK", "4. Export Android NDK project" },
    { "5. Compilar APK", "5. Build APK" },
    { "Firma del APK (opcional)", "APK signing (optional)" },
    { "Sin keystore y contraseña el APK se firma en modo Debug.", "Without a keystore and password the APK is signed in Debug mode." },
    { "Ruta del keystore (.jks):", "Keystore path (.jks):" },
    { "Explorar", "Browse" },
    { "Alias de clave:", "Key alias:" },
    { "Contraseña del keystore:", "Keystore password:" },
    { "Contraseña de la clave:", "Key password:" },
    { "Opciones avanzadas", "Advanced options" },
    { "Re-escanear Funciones MIPS", "Rescan MIPS functions" },
    { "Exportar Mapa de Símbolos (.TOML)", "Export symbol map (.TOML)" },
    { "HERRAMIENTAS", "TOOLS" },
    { "Volver a comprobar", "Check again" },
    { "Seleccionar ROM de Nintendo 64", "Select a Nintendo 64 ROM" },
    { "Seleccionar Keystore", "Select keystore" },
    { "Todos los archivos", "All files" },
    { "Todos", "All" },
    { "Selecciona una ROM de Nintendo 64 para empezar", "Select a Nintendo 64 ROM to start" },
    { "Destino del port:", "Port target:" },
    { "Android (Teléfono / Tablet)", "Android (Phone / Tablet)" },
    { "Meta Quest 2 / 3 (OpenXR)", "Meta Quest 2 / 3 (OpenXR)" },
    { "4. Exportar Proyecto Meta Quest (OpenXR)", "4. Export Meta Quest project (OpenXR)" },
    { "Proyecto Meta Quest listo.", "Meta Quest project ready." },
    { "Falta third_party/openxr (OpenXR de Khronos): ejecuta python scripts/preparar_openxr.py", "third_party/openxr (Khronos OpenXR) is missing: run python scripts/preparar_openxr.py" },
    { "Falta la plantilla de Meta Quest: {}", "The Meta Quest template is missing: {}" },
    { "No se pudo copiar las cabeceras de OpenXR: {}", "Could not copy the OpenXR headers: {}" },
    { "No se pudo copiar el cargador de OpenXR: {}", "Could not copy the OpenXR loader: {}" },
    { "OpenXR (Quest)", "OpenXR (Quest)" },
    { "Dispositivo ADB:", "ADB device:" },
    { "Refrescar", "Refresh" },
    { "Instalar APK", "Install APK" },
    { "Instalar y Abrir", "Install and Open" },
    { "Sin dispositivos conectados", "No devices connected" },
    { "No se encuentra adb.exe", "adb.exe not found" },
    { "adb no respondio", "adb did not respond" },
    { "(acepta la depuración USB en el dispositivo)", "(accept USB debugging on the device)" },
    { "Acepta el aviso de depuración USB en la pantalla del dispositivo y pulsa Refrescar.", "Accept the USB debugging prompt on the device screen and press Refresh." },
    { "Compila el APK para poder instalarlo.", "Build the APK to be able to install it." },
    { "Buscando dispositivos ADB", "Looking for ADB devices" },
    { "Instalando el APK", "Installing the APK" },
    { "Instalando y abriendo el juego", "Installing and opening the game" },
    { "Instalación cancelada", "Installation cancelled" },
    { "No se pudo instalar el APK", "Could not install the APK" },
    { "APK instalado, pero no se pudo abrir", "APK installed, but it could not be opened" },
    { "APK instalado y abierto", "APK installed and opened" },
    { "APK instalado", "APK installed" },
    { "Error de ADB", "ADB error" },
    { "Windows (.exe)", "Windows (.exe)" },
    { "4. Exportar Proyecto Windows (.exe)", "4. Export Windows project (.exe)" },
    { "5. Compilar EXE (MSVC)", "5. Build EXE (MSVC)" },
    { "Proyecto Windows listo.", "Windows project ready." },
    { "Juego para Windows compilado", "Windows game built" },
    { "Abrir la carpeta del .exe", "Open the .exe folder" },
    { "Exportando el proyecto Windows", "Exporting the Windows project" },
    { "Compilando el .exe", "Building the .exe" },
    { "La exportación del proyecto Windows", "The Windows project export" },
    { "La compilación del .exe", "The .exe build" },
    { "Plantilla Windows", "Windows template" },
    { "Visual Studio (MSVC)", "Visual Studio (MSVC)" },
    { "No se encuentra cmake.exe", "cmake.exe not found" },
    { "Instala CMake (cmake.org) y añádelo al PATH.", "Install CMake (cmake.org) and add it to PATH." },
    { "No se encuentra Visual Studio con C++", "Visual Studio with C++ not found" },
    { "Instala Visual Studio (o Build Tools) con la carga de trabajo «Desarrollo para el escritorio con C++».", "Install Visual Studio (or Build Tools) with the \"Desktop development with C++\" workload." },
    { "No se encuentra third_party/openxr", "third_party/openxr not found" },
    { "Ejecuta python scripts/preparar_openxr.py (descarga el cargador oficial de Khronos, unos 4 MB).", "Run python scripts/preparar_openxr.py (downloads the official Khronos loader, about 4 MB)." },
    // ---- Pestanas, tabla y registro ----
    { "  Resumen  ", "  Summary  " },
    { "  Funciones MIPS  ", "  MIPS functions  " },
    { "  Registro técnico  ", "  Technical log  " },
    { "Carga una ROM para ver sus funciones.", "Load a ROM to see its functions." },
    { "FUNCIONES MIPS DETECTADAS ({})", "DETECTED MIPS FUNCTIONS ({})" },
    { "Direccion VRAM", "VRAM address" },
    { "Nombre de Funcion", "Function name" },
    { "Tamano (Bytes)", "Size (bytes)" },
    { "CONSOLA DE SALIDA", "OUTPUT CONSOLE" },
    { "Copiar Ultima Etapa", "Copy last stage" },
    { "Copiar Todo", "Copy all" },
    { "Limpiar", "Clear" },
    { "Listo.", "Ready." },
    // ---- Etapas y barra de avance ----
    { "Código C", "C code" },
    { "Proyecto Android", "Android project" },
    { "Pendiente", "Pending" },
    { "En curso...", "Running..." },
    { "Listo", "Done" },
    { "Error", "Error" },
    { "Cancelado", "Cancelled" },
    { "Opcional", "Optional" },
    { "Cancelando...", "Cancelling..." },
    { "Sin tareas en curso", "No task running" },
    { "Cancelar", "Cancel" },
    { "Analizando la ROM", "Analyzing the ROM" },
    { "Aplicando parches", "Applying patches" },
    { "Exportando símbolos", "Exporting symbols" },
    { "Recompilando a C", "Recompiling to C" },
    { "Exportando el proyecto Android", "Exporting the Android project" },
    { "Compilando el APK", "Building the APK" },
    { "Comprobando herramientas", "Checking tools" },
    { "Leyendo la cabecera de la ROM", "Reading the ROM header" },
    { "Buscando el código principal", "Finding the main code" },
    { "Buscando bloques comprimidos", "Finding compressed blocks" },
    { "Buscando overlays reubicables", "Finding relocatable overlays" },
    { "Descomprimiendo bloques con código", "Decompressing code blocks" },
    { "Arrancando el juego en el emulador interno", "Booting the game in the internal emulator" },
    { "Detectando funciones MIPS", "Detecting MIPS functions" },
    { "Comprobando los parches de mods", "Checking mod patches" },
    { "Aplicando {}", "Applying {}" },
    { "Generando el mapa de símbolos", "Generating the symbol map" },
    { "Preparando la ROM", "Preparing the ROM" },
    { "Traduciendo MIPS a C", "Translating MIPS to C" },
    { "Recuperando funciones grandes o cortadas", "Recovering large or split functions" },
    { "Recuperando funciones grandes o cortadas ({} de {})", "Recovering large or split functions ({} of {})" },
    { "Compilando el código nativo ({} de {} archivos)", "Compiling native code ({} of {} files)" },
    { "Comprobando el resultado", "Checking the result" },
    { "Copiando la plantilla Android", "Copying the Android template" },
    { "Analizando las rutinas del sistema", "Analyzing system routines" },
    { "Adaptando el código C recompilado", "Adapting the recompiled C code" },
    { "Generando las funciones de apoyo", "Generating support functions" },
    { "Generando la tabla de funciones", "Generating the function table" },
    { "Copiando la ROM, el icono y los trucos", "Copying the ROM, icon and cheats" },
    { "Iniciando Gradle", "Starting Gradle" },
    { "Configurando CMake", "Configuring CMake" },
    { "Compilando el código nativo", "Compiling native code" },
    { "Reuniendo las bibliotecas", "Collecting libraries" },
    { "Reduciendo la biblioteca nativa", "Stripping the native library" },
    { "Empaquetando y firmando el APK", "Packaging and signing the APK" },
    { "Terminando", "Finishing" },
    { "Preparando el proyecto ({})", "Preparing the project ({})" },
    // ---- Avisos ----
    { "Ver registro técnico", "Show technical log" },
    { "Abrir la carpeta del APK", "Open the APK folder" },
    { "ROM analizada: {} funciones detectadas.", "ROM analyzed: {} functions detected." },
    { "Siguiente paso: marca los mods que quieras (opcional) y recompila a código C.",
      "Next step: tick any mods you want (optional) and recompile to C code." },
    { "Sigue cargada la ROM anterior.", "The previous ROM is still loaded." },
    { "Análisis cancelado.", "Analysis cancelled." },
    { "No se reconoce el archivo como una ROM de Nintendo 64.", "The file is not recognized as a Nintendo 64 ROM." },
    { "{} parche(s) aplicados a una copia de la ROM.", "{} patch(es) applied to a copy of the ROM." },
    { "La ROM original no se ha modificado. Siguiente paso: recompilar a código C.",
      "The original ROM was not modified. Next step: recompile to C code." },
    { "Aplicación de parches cancelada.", "Patching cancelled." },
    { "No se pudieron aplicar los parches. Sigue cargada la ROM anterior.", "The patches could not be applied. The previous ROM is still loaded." },
    { "No se pudo leer la ROM original.", "Could not read the original ROM." },
    { "No se pudo escribir la copia parcheada en {}", "Could not write the patched copy to {}" },
    { "No se pudo guardar la copia parcheada: {}", "Could not save the patched copy: {}" },
    { "La ROM parcheada no se reconoce.", "The patched ROM is not recognized." },
    { "Mapa de símbolos exportado.", "Symbol map exported." },
    { "Exportación de símbolos cancelada.", "Symbol export cancelled." },
    { "No se pudo exportar el mapa de símbolos.", "Could not export the symbol map." },
    { "Código C generado: {} funciones compiladas.", "C code generated: {} functions compiled." },
    { "{} sin traducir a C (en el APK se interpretan o quedan vacías). Siguiente paso: exportar el proyecto Android.",
      "{} not translated to C (in the APK they are interpreted or left empty). Next step: export the Android project." },
    { "Siguiente paso: exportar el proyecto Android.", "Next step: export the Android project." },
    { "Proyecto Android listo.", "Android project ready." },
    { "APK compilado ({} MB).", "APK built ({} MB)." },
    { "APK compilado.", "APK built." },
    { "Tarea cancelada.", "Task cancelled." },
    { "La tarea se detuvo por un error inesperado.", "The task stopped because of an unexpected error." },
    { "{} no se completó.", "{} did not finish." },
    { "{} se ha detenido antes de terminar.", "{} was stopped before finishing." },
    { "La recompilación a C", "Recompiling to C" },
    { "La exportación del proyecto Android", "Exporting the Android project" },
    { "La compilación del APK", "Building the APK" },
    { "Revisa el registro técnico.", "Check the technical log." },
    // ---- Fallos de Gradle y del motor ----
    { "Gradle no encuentra el Android SDK: revisa sdk.dir en templates/android_ndk/local.properties.",
      "Gradle cannot find the Android SDK: check sdk.dir in templates/android_ndk/local.properties." },
    { "Falta el NDK de Android que pide el proyecto.", "The Android NDK required by the project is missing." },
    { "La instalación del NDK está incompleta: reinstálalo desde el SDK Manager.", "The NDK installation is incomplete: reinstall it from the SDK Manager." },
    { "La contraseña del keystore no es correcta.", "The keystore password is wrong." },
    { "El alias de la clave no existe en ese keystore.", "The key alias does not exist in that keystore." },
    { "La contraseña de la clave no es correcta.", "The key password is wrong." },
    { "No queda espacio en disco.", "No disk space left." },
    { "Gradle no pudo descargar una dependencia: comprueba la conexión a internet.", "Gradle could not download a dependency: check your internet connection." },
    { "Falló el enlazado del código nativo. Vuelve a exportar el proyecto antes de compilar.",
      "Linking the native code failed. Export the project again before building." },
    { "Falló la compilación del código nativo.", "Compiling the native code failed." },
    { "Hay un problema con Java: revisa la variable de entorno JAVA_HOME.", "There is a problem with Java: check the JAVA_HOME environment variable." },
    { "Directorio fuente no existe: {}", "Source folder does not exist: {}" },
    { "El APK generado no existe: {}", "The generated APK does not exist: {}" },
    { "El directorio de recompilacion no existe: {}", "The recompilation folder does not exist: {}" },
    { "El proyecto Android no existe: {}", "The Android project does not exist: {}" },
    { "Gradle termino con codigo de salida: {}", "Gradle exited with code: {}" },
    { "La plantilla no existe: {}", "The template does not exist: {}" },
    { "No se encontro N64Recomp.exe.", "N64Recomp.exe was not found." },
    { "No se pudo abrir {} para actualizar", "Could not open {} for updating" },
    { "No se pudo calcular la ruta relativa: {}", "Could not compute the relative path: {}" },
    { "No se pudo copiar el APK a: {}", "Could not copy the APK to: {}" },
    { "No se pudo copiar el archivo: {}", "Could not copy the file: {}" },
    { "No se pudo copiar normalized.z64 a assets/", "Could not copy normalized.z64 to assets/" },
    { "No se pudo crear el directorio {}: {}", "Could not create the {} folder: {}" },
    { "No se pudo crear el directorio: {}", "Could not create the folder: {}" },
    { "No se pudo crear el pipe para Gradle (WinError: {}", "Could not create the Gradle pipe (WinError: {}" },
    { "No se pudo ejecutar N64Recomp.exe (WinError: {}", "Could not run N64Recomp.exe (WinError: {}" },
    { "No se pudo eliminar el directorio de salida previo: {}", "Could not delete the previous output folder: {}" },
    { "No se pudo escribir keystore.properties en: {}", "Could not write keystore.properties in: {}" },
    { "No se pudo escribir {}", "Could not write {}" },
    { "No se pudo exportar symbols.toml", "Could not export symbols.toml" },
    { "No se pudo lanzar Gradle (WinError: {}", "Could not start Gradle (WinError: {}" },
    { "No se pudo recorrer el directorio de recompilacion", "Could not scan the recompilation folder" },
    { "No se pudo recorrer el directorio: {}", "Could not scan the folder: {}" },
    { "No se pudo resolver el directorio de salida: {}", "Could not resolve the output folder: {}" },
    // ---- Resumen del juego ----
    { "América (NTSC)", "America (NTSC)" },
    { "Japón (NTSC)", "Japan (NTSC)" },
    { "Europa (PAL)", "Europe (PAL)" },
    { "Alemania (PAL)", "Germany (PAL)" },
    { "Francia (PAL)", "France (PAL)" },
    { "España (PAL)", "Spain (PAL)" },
    { "Italia (PAL)", "Italy (PAL)" },
    { "Australia (PAL)", "Australia (PAL)" },
    { "Brasil", "Brazil" },
    { "Todas las regiones", "All regions" },
    { "Región desconocida", "Unknown region" },
    { "sin logo", "no logo" },
    { "Chip CIC", "CIC chip" },
    { "detectado", "detected" },
    { "no reconocido", "not recognized" },
    { "Funciones detectadas", "Functions detected" },
    { "en el análisis", "by the analysis" },
    { "Funciones compiladas", "Functions compiled" },
    { "sin recompilar", "not recompiled" },
    { "de {}: todas", "of {}: all" },
    { "de {} ({} %)", "of {} ({} %)" },
    { "{} % en el APK", "{} % in the APK" },
    { "MODS DISPONIBLES EN mods/{}/", "MODS AVAILABLE IN mods/{}/" },
    { "  Usando una copia con {} parche(s) aplicados", "  Using a copy with {} patch(es) applied" },
    { "TRADUCCIONES", "TRANSLATIONS" },
    { "HACKS", "HACKS" },
    { "TRUCOS", "CHEATS" },
    { "No hay ninguno en mods/{}/{}.", "None in mods/{}/{}." },
    { "Idioma: {}", "Language: {}" },
    { "Espanol", "Spanish" },
    { "Ingles", "English" },
    { "Frances", "French" },
    { "Aleman", "German" },
    { "Italiano", "Italian" },
    { "Portugues", "Portuguese" },
    { "Japones", "Japanese" },
    { "{} truco", "{} cheat" },
    { "{} trucos", "{} cheats" },
    { "{} truco ({} no admitidos)", "{} cheat ({} unsupported)" },
    { "{} trucos ({} no admitidos)", "{} cheats ({} unsupported)" },
    { "Incluye {} (mismo resultado)", "Includes {} (same result)" },
    { "Sin parche .bps / .ips / .xdelta", "No .bps / .ips / .xdelta patch" },
    { "Ninguno de sus parches sirve para esta ROM.", "None of its patches work with this ROM." },
    { "No sirven para esta ROM ({})", "Not usable with this ROM ({})" },
    { "Aplicar parches marcados ({}) y analizar", "Apply ticked patches ({}) and analyze" },
    { "Volver a la ROM original", "Back to the original ROM" },
    { "Los parches se aplican a una copia temporal. Los trucos van dentro del APK y se activan desde el menú del juego.",
      "Patches are applied to a temporary copy. Cheats go inside the APK and are enabled from the in-game menu." },
    // ---- Parches ----
    { "{} / {}: {}", "{} / {}: {}" },
    { "no se pudo leer el parche", "could not read the patch" },
    { "parche IPS truncado (falta la marca EOF)", "truncated IPS patch (missing EOF mark)" },
    { "parche BPS truncado", "truncated BPS patch" },
    { "el parche BPS está dañado (CRC32 propio incorrecto)", "the BPS patch is damaged (its own CRC32 is wrong)" },
    { "cabecera BPS no válida", "invalid BPS header" },
    { "esta ROM no es la que espera el parche BPS (tamaño o CRC32 distintos: otra región o revisión)",
      "this is not the ROM the BPS patch expects (different size or CRC32: another region or revision)" },
    { "el parche esperaba la ROM en otro orden de bytes; se ha convertido", "the patch expected another byte order; the ROM was converted" },
    { "parche BPS no válido (escribe fuera de la ROM)", "invalid BPS patch (writes outside the ROM)" },
    { "parche BPS no válido (lee fuera de la ROM)", "invalid BPS patch (reads outside the ROM)" },
    { "parche BPS no válido (copia fuera de la ROM)", "invalid BPS patch (copies from outside the ROM)" },
    { "parche BPS no válido (copia adelantada)", "invalid BPS patch (copies ahead of itself)" },
    { "el resultado del parche BPS no coincide con su CRC32", "the BPS patch result does not match its CRC32" },
    { "el parche xdelta usa una tabla de códigos propia, no admitida", "the xdelta patch uses a custom code table, which is not supported" },
    { "el parche xdelta esta comprimido por dentro (djw, fgk o lzma), no admitido; {}",
      "the xdelta patch is internally compressed (djw, fgk or lzma), which is not supported; {}" },
    { "parche xdelta truncado o no válido", "truncated or invalid xdelta patch" },
    { "esta ROM es más corta de lo que espera el parche xdelta (otra región o revisión)",
      "this ROM is shorter than the xdelta patch expects (another region or revision)" },
    { "parche xdelta no válido (ventana desbordada)", "invalid xdelta patch (window overflow)" },
    { "parche xdelta truncado", "truncated xdelta patch" },
    { "parche xdelta no válido (dirección de copia)", "invalid xdelta patch (copy address)" },
    { "esta ROM no es la que espera el parche xdelta (suma de control distinta: otra región o revisión)",
      "this is not the ROM the xdelta patch expects (different checksum: another region or revision)" },
    { "la ROM de origen no es válida", "the source ROM is not valid" },
    { "formato de parche no reconocido (se admiten IPS, BPS y xdelta)", "unknown patch format (IPS, BPS and xdelta are supported)" },
    { "Parece hecho para la versión {} y tu ROM es {}. Un .ips no lo comprueba: el juego puede fallar.",
      "It seems made for the {} version and your ROM is {}. An .ips does not check this: the game may fail." },
    { "Parece hecho para la revisión 1.{} y tu ROM es la 1.{}. Un .ips no lo comprueba: el juego puede fallar.",
      "It seems made for revision 1.{} and your ROM is 1.{}. An .ips does not check this: the game may fail." },
    { "La versión {} del mismo parche no sirve para tu ROM: este .ips seguramente tampoco.",
      "The {} version of the same patch does not work with your ROM: this .ips probably does not either." },
    { "europea (PAL)", "European (PAL)" },
    { "europea", "European" },
    { "japonesa", "Japanese" },
    { "americana", "American" },
    // ---- Herramientas ----
    { "Faltan herramientas: puedes analizar ROMs, pero alguna etapa fallará hasta instalarlas.",
      "Some tools are missing: you can analyze ROMs, but a stage will fail until you install them." },
    { "[FALTA]", "[MISSING]" },
    { "Comprobando...", "Checking..." },
    { "Sin comprobar", "Not checked" },
    { "Plantilla Android", "Android template" },
    { "CMake del SDK", "SDK CMake" },
    { "Vuelve a compilar N64RecompStudio: la carpeta templates se copia junto al programa.",
      "Rebuild N64RecompStudio: the templates folder is copied next to the program." },
    { "No hay ninguna ruta configurada", "No path configured" },
    { "No existe la carpeta {}", "Folder does not exist: {}" },
    { "Instala Android Studio y escribe la ruta del SDK en templates/android_ndk/local.properties (sdk.dir=...).",
      "Install Android Studio and write the SDK path in templates/android_ndk/local.properties (sdk.dir=...)." },
    { "Falta la plataforma android-{} en {}", "Platform android-{} is missing in {}" },
    { "Android Studio > SDK Manager > SDK Platforms: instala Android API {}.", "Android Studio > SDK Manager > SDK Platforms: install Android API {}." },
    { "Faltan las Build-Tools en {}", "Build-Tools are missing in {}" },
    { "Android Studio > SDK Manager > SDK Tools: instala Android SDK Build-Tools.", "Android Studio > SDK Manager > SDK Tools: install Android SDK Build-Tools." },
    { "{} en {}ndk{}", "{} in {}ndk{}" },
    { "Falta la versión {} (instaladas: {})", "Version {} is missing (installed: {})" },
    { "Falta la versión {}", "Version {} is missing" },
    { "Android Studio > SDK Manager > SDK Tools > Show Package Details > NDK: instala {}.",
      "Android Studio > SDK Manager > SDK Tools > Show Package Details > NDK: install {}." },
    { "Android Studio > SDK Manager > SDK Tools > CMake: instala {}.", "Android Studio > SDK Manager > SDK Tools > CMake: install {}." },
    { "Se usara gradlew.bat (la primera compilacion lo descarga)", "gradlew.bat will be used (the first build downloads it)" },
    { "No hay gradle.bat en la cache ni gradlew.bat en la plantilla", "No gradle.bat in the cache and no gradlew.bat in the template" },
    { "Abre cualquier proyecto en Android Studio una vez para que descargue Gradle.", "Open any project in Android Studio once so it downloads Gradle." },
    { "JAVA_HOME apunta a una carpeta sin Java: {}", "JAVA_HOME points to a folder without Java: {}" },
    { "No se encuentra java.exe", "java.exe not found" },
    { "Instala un JDK 17 y define la variable de entorno JAVA_HOME.", "Install JDK 17 and set the JAVA_HOME environment variable." },
    { "No se encuentra N64Recomp.exe", "N64Recomp.exe not found" },
    { "Compila third_party/N64Recomp en modo Release.", "Build third_party/N64Recomp in Release mode." },
};

struct Pattern {
    std::vector<std::string> pieces;  // texto fijo antes, entre y despues de las partes variables
    std::string english;
    size_t fixed = 0;
};

Language g_language = Language::Spanish;
std::unordered_map<std::string, std::string> g_cache;  // del idioma elegido

std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> pieces;
    size_t from = 0;
    for (size_t at = text.find("{}"); at != std::string::npos; at = text.find("{}", from)) {
        pieces.push_back(text.substr(from, at - from));
        from = at + 2;
    }
    pieces.push_back(text.substr(from));
    return pieces;
}

const std::unordered_map<std::string, std::string>& exact() {
    static const std::unordered_map<std::string, std::string> map = [] {
        std::unordered_map<std::string, std::string> m;
        for (const Entry& e : kEnglish)
            if (std::string(e.es).find("{}") == std::string::npos) m.emplace(e.es, e.en);
        return m;
    }();
    return map;
}

const std::vector<Pattern>& patterns() {
    static const std::vector<Pattern> list = [] {
        std::vector<Pattern> v;
        for (const Entry& e : kEnglish) {
            if (std::string(e.es).find("{}") == std::string::npos) continue;
            Pattern p{ split(e.es), e.en };
            for (const std::string& piece : p.pieces) p.fixed += piece.size();
            v.push_back(std::move(p));
        }
        // Las mas concretas primero
        std::stable_sort(v.begin(), v.end(), [](const Pattern& a, const Pattern& b) { return a.fixed > b.fixed; });
        return v;
    }();
    return list;
}

bool matches(const std::string& text, const std::vector<std::string>& pieces, std::vector<std::string>& parts) {
    parts.clear();
    if (text.compare(0, pieces.front().size(), pieces.front()) != 0) return false;
    size_t at = pieces.front().size();
    for (size_t i = 1; i < pieces.size(); ++i) {
        const std::string& piece = pieces[i];
        size_t found;
        if (i + 1 == pieces.size()) {  // el ultimo trozo cierra el texto
            if (text.size() < at + piece.size() || text.compare(text.size() - piece.size(), piece.size(), piece) != 0) return false;
            found = text.size() - piece.size();
        }
        else {
            found = text.find(piece, at);
            if (found == std::string::npos) return false;
        }
        if (found == at) return false;  // una parte variable nunca esta vacia
        parts.push_back(text.substr(at, found - at));
        at = found + piece.size();
    }
    return true;
}

std::string translate(const std::string& text, int depth) {
    const auto found = exact().find(text);
    if (found != exact().end()) return found->second;
    if (depth > 3) return text;
    std::vector<std::string> parts;
    for (const Pattern& p : patterns()) {
        if (!matches(text, p.pieces, parts)) continue;
        const std::vector<std::string> out = split(p.english);
        std::string result = out.front();
        for (size_t i = 1; i < out.size(); ++i) result += (i - 1 < parts.size() ? translate(parts[i - 1], depth + 1) : std::string()) + out[i];
        return result;
    }
    return text;
}

}  // namespace

Language currentLanguage() { return g_language; }

void setLanguage(Language language) {
    if (language == g_language) return;
    g_language = language;
    g_cache.clear();
}

std::string readConfig(const std::filesystem::path& config, const std::string& key) {
    std::ifstream in(config);
    std::string line, value;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind(key + "=", 0) == 0) value = line.substr(key.size() + 1);
    }
    return value;
}

bool writeConfig(const std::filesystem::path& config, const std::string& key, const std::string& value) {
    std::vector<std::string> lines;
    {
        std::ifstream in(config);
        std::string line;
        while (std::getline(in, line))
            if (line.rfind(key + "=", 0) != 0) lines.push_back(line);
    }
    if (lines.empty()) lines.push_back("[studio]");
    lines.push_back(key + "=" + value);
    std::ofstream out(config, std::ios::trunc);
    for (const std::string& line : lines) out << line << '\n';
    out.flush();
    return static_cast<bool>(out);
}

void loadLanguage(const std::filesystem::path& config) {
    const std::string value = readConfig(config, "idioma");
    if (value == "en") setLanguage(Language::English);
    else if (value == "es") setLanguage(Language::Spanish);
}

bool saveLanguage(const std::filesystem::path& config) { return writeConfig(config, "idioma", g_language == Language::English ? "en" : "es"); }

const char* T(const std::string& spanish) {
    const auto cached = g_cache.find(spanish);
    if (cached != g_cache.end()) return cached->second.c_str();
    std::string result = g_language == Language::English ? translate(spanish, 0) : spanish;
    return g_cache.emplace(spanish, std::move(result)).first->second.c_str();
}

std::string L(const char* spanish) { return std::string(T(spanish)) + "###" + spanish; }
