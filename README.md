# N64RecompStudio

ES: Por favor, considere ayudar donando algo de dinero. Ayuda a que pague los servicios y pueda dedicarle más tiempo a reparar todo errores o agregar funciones.

EN: Please consider donating. It can help paying for services and allowes me to keep updating.

## Español

N64RecompStudio es un programa de escritorio para Windows que analiza una ROM de Nintendo 64 (`.z64`, `.n64`, `.v64`), detecta sus funciones MIPS, las recompila a C con [N64Recomp](https://github.com/N64Recomp/N64Recomp) y genera un port nativo.

**No se incluyen ROMs ni datos de juegos. Cada usuario aporta sus propias ROMs.** Que un juego compile no significa que funcione: la compatibilidad varía mucho (ver `compatibilidad_apk.md` y `compatibilidad_windows.md`).

### Destinos

| Destino | Resultado |
|---|---|
| Android (arm64-v8a, Android 8 o posterior) | APK |
| Meta Quest 2 / 3 (OpenXR) | APK |
| Windows (64 bits) | `.exe` |

### Requisitos

Para compilar el Studio:

- Windows de 64 bits.
- Visual Studio o Build Tools con «Desarrollo para el escritorio con C++».
- [CMake](https://cmake.org) 3.20 o posterior (4.2 o posterior con Visual Studio 2026), [Git](https://git-scm.com) y [Python 3](https://www.python.org), los tres en el `PATH`.

Además, según el destino:

- **Windows:** nada más.
- **Android:** Android SDK con la plataforma 34 y las Build-Tools, NDK 25.1.8937393, CMake 3.22.1 del SDK y un JDK 17.
- **Meta Quest:** lo mismo que Android y `python scripts/preparar_openxr.py`.

### Compilar el Studio

```powershell
git clone https://github.com/cheke18/N64RecompStudio.git
cd N64RecompStudio
python scripts/preparar_dependencias.py --compilar
cmake -S . -B build -A x64
cmake --build build --config Release
```

El tercer paso descarga Dear ImGui y N64Recomp en versiones fijas dentro de `third_party/`, aplica `scripts/parches/n64recomp.patch` y compila N64Recomp dos veces (la segunda sirve para las funciones grandes). No toca una carpeta de `third_party/` que ya tuvieras.

El programa queda en `build/Release/N64RecompStudio.exe`.

### SDK de Android

La ruta del SDK se lee de `templates/android_ndk/local.properties`, que trae la del autor. Cambia `sdk.dir=` por la tuya (con `/`), o borra esa línea para usar la variable `ANDROID_HOME`. Después vuelve a ejecutar `cmake --build build --config Release`, que copia las plantillas junto al programa.

### Uso

1. Abre `N64RecompStudio.exe` y selecciona tu ROM.
2. Opcional: marca mods en la pestaña Resumen.
3. Pulsa «Recompilar ROM a Código C».
4. Elige el destino y pulsa «Exportar Proyecto».
5. Pulsa «Compilar APK» o «Compilar EXE».

Los resultados quedan junto al programa: `apk_out/<ID>.apk` (`<ID>_Quest.apk` para Quest) o `win_out/<ID>/<ID>.exe` con su carpeta `assets`. Con un dispositivo conectado por ADB, el Studio puede instalar el APK. Las carpetas de recompilación y de proyecto de ese juego se borran y se rehacen cada vez.

Teclado en Windows: flechas = stick, X = A, C = B, Z = Z, Intro = Start, A = L, S = R, I/K/J/L = botones C, T/G/F/H = cruceta, Esc = menú, F11 = pantalla completa.

Sin ventana, `N64RecompCli.exe` analiza, recompila y exporta:

```powershell
build/Release/N64RecompCli.exe --rom juego.z64 --plantilla build/Release/templates/android_ndk --recomp salida/c --proyecto salida/proyecto --destino windows --exe salida/exe
```

**Las carpetas de `--recomp` y `--proyecto` se borran antes de escribir en ellas.** `--destino` admite `android`, `quest` y `windows`; con los dos primeros el APK se compila aparte con Gradle.

## English

N64RecompStudio is a Windows desktop program that analyzes a Nintendo 64 ROM (`.z64`, `.n64`, `.v64`), detects its MIPS functions, recompiles them to C with [N64Recomp](https://github.com/N64Recomp/N64Recomp) and generates a native port.

**No ROMs or game data are included. Users supply their own ROMs.** A game that compiles is not necessarily a game that works: compatibility varies a lot (see `compatibilidad_apk.md` and `compatibilidad_windows.md`, in Spanish).

### Targets

| Target | Output |
|---|---|
| Android (arm64-v8a, Android 8 or newer) | APK |
| Meta Quest 2 / 3 (OpenXR) | APK |
| Windows (64-bit) | `.exe` |

### Requirements

To build the Studio:

- 64-bit Windows.
- Visual Studio or Build Tools with "Desktop development with C++".
- [CMake](https://cmake.org) 3.20 or newer (4.2 or newer with Visual Studio 2026), [Git](https://git-scm.com) and [Python 3](https://www.python.org), all three on the `PATH`.

Plus, depending on the target:

- **Windows:** nothing else.
- **Android:** Android SDK with platform 34 and Build-Tools, NDK 25.1.8937393, the SDK's CMake 3.22.1 and a JDK 17.
- **Meta Quest:** same as Android, plus `python scripts/preparar_openxr.py`.

### Build the Studio

```powershell
git clone https://github.com/cheke18/N64RecompStudio.git
cd N64RecompStudio
python scripts/preparar_dependencias.py --compilar
cmake -S . -B build -A x64
cmake --build build --config Release
```

The third step downloads Dear ImGui and N64Recomp at pinned versions into `third_party/`, applies `scripts/parches/n64recomp.patch` and builds N64Recomp twice (the second build handles large functions). It does not touch a `third_party/` folder you already had. The scripts print their messages in Spanish.

The program ends up at `build/Release/N64RecompStudio.exe`.

### Android SDK

The SDK path is read from `templates/android_ndk/local.properties`, which holds the author's path. Change `sdk.dir=` to yours (using `/`), or delete that line to use the `ANDROID_HOME` variable. Then run `cmake --build build --config Release` again, which copies the templates next to the program.

### Usage

The interface is available in Spanish and English.

1. Open `N64RecompStudio.exe` and select your ROM.
2. Optional: tick mods on the Summary tab.
3. Click "Recompile ROM to C code".
4. Choose the target and export the project.
5. Build the APK or the EXE.

Results are written next to the program: `apk_out/<ID>.apk` (`<ID>_Quest.apk` for Quest) or `win_out/<ID>/<ID>.exe` with its `assets` folder. With a device connected over ADB, the Studio can install the APK. That game's recompilation and project folders are deleted and rebuilt every time.

Windows keyboard: arrows = stick, X = A, C = B, Z = Z, Enter = Start, A = L, S = R, I/K/J/L = C buttons, T/G/F/H = D-pad, Esc = menu, F11 = fullscreen.

Without a window, `N64RecompCli.exe` analyzes, recompiles and exports:

```powershell
build/Release/N64RecompCli.exe --rom game.z64 --plantilla build/Release/templates/android_ndk --recomp out/c --proyecto out/project --destino windows --exe out/exe
```

**The `--recomp` and `--proyecto` folders are deleted before being written.** `--destino` accepts `android`, `quest` and `windows`; with the first two, the APK is built separately with Gradle.
