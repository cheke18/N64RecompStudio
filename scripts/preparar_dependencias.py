"""Prepara third_party/imgui y third_party/N64Recomp en las versiones exactas con las que se desarrolla el Studio.

    python scripts/preparar_dependencias.py             # descarga lo que falte (necesita git)
    python scripts/preparar_dependencias.py --compilar  # ademas compila N64Recomp con CMake y MSVC

Cada repositorio se pide por el SHA de su commit, asi que git comprueba el contenido; los submodulos de N64Recomp quedan
fijados por ese mismo commit. A N64Recomp se le aplica scripts/parches/n64recomp.patch (los cambios locales del proyecto).

--compilar deja los dos ejecutables que busca src/RecompilerEngine.cpp:
  build/Release/N64Recomp.exe    con el parche: el motor principal, que omite las funciones de mas de 400 instrucciones
  build_dbg/Debug/N64Recomp.exe  sin el parche: recompila una a una esas funciones grandes

Una carpeta que ya exista y no la haya creado este script NO se toca. third_party/ no va a Git: este script es lo que lo rehace.
Para Meta Quest hace falta ademas scripts/preparar_openxr.py.
"""
import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
THIRD_PARTY = os.path.join(ROOT, "third_party")
PATCH = os.path.join(ROOT, "scripts", "parches", "n64recomp.patch")
# Se crea dentro de .git al terminar: distingue lo que preparo este script de una copia del usuario o a medias
MARK = os.path.join(".git", "preparar_dependencias.txt")

IMGUI = ("imgui", "https://github.com/ocornut/imgui.git", "77fe4588e6af934b4167b91312174ca3fbb0d71a")  # 1.93.1 WIP
N64RECOMP = ("N64Recomp", "https://github.com/N64Recomp/N64Recomp.git", "598ce2080004a5672d604dceadbda436045307b7")


def run(*command, cwd=None, data=None):
    print(">", " ".join(command), flush=True)
    try:
        subprocess.run(command, cwd=cwd, input=data, check=True)
    except FileNotFoundError:
        sys.exit("No se encuentra %s: instalalo y anadelo al PATH" % command[0])
    except subprocess.CalledProcessError as error:
        sys.exit("Fallo (codigo %d): %s" % (error.returncode, " ".join(command)))


def apply_patch(folder, *options):
    # El parche se pasa con LF aunque git lo haya convertido a CRLF al clonar en Windows
    with open(PATCH, "rb") as f:
        data = f.read().replace(b"\r\n", b"\n")
    run("git", "apply", "--whitespace=nowarn", *options, "-", cwd=folder, data=data)


def fetch(name, url, commit):
    """Descarga el commit fijado. Devuelve False si la carpeta ya estaba y no es de este script."""
    folder = os.path.join(THIRD_PARTY, name)
    if os.path.exists(folder) and os.listdir(folder):
        mark = os.path.join(folder, MARK)
        if not os.path.isfile(mark):
            print("%s ya existe y no la creo este script: no se toca (borrala para rehacerla)" % folder)
            return False
        with open(mark) as f:
            if f.read().strip() != commit:
                sys.exit("%s es de otra version: borrala y vuelve a ejecutar este script" % folder)
        print("%s ya esta en %s" % (name, commit))
        return True
    os.makedirs(folder, exist_ok=True)
    run("git", "init", "--quiet", cwd=folder)
    run("git", "config", "core.autocrlf", "false", cwd=folder)
    run("git", "fetch", "--quiet", "--depth", "1", url, commit, cwd=folder)
    run("git", "checkout", "--quiet", "--detach", commit, cwd=folder)
    if os.path.isfile(os.path.join(folder, ".gitmodules")):
        run("git", "submodule", "update", "--init", "--recursive", "--depth", "1", cwd=folder)
    if name == N64RECOMP[0]:
        apply_patch(folder)
    with open(os.path.join(folder, MARK), "w") as f:
        f.write(commit + "\n")
    print("%s listo en %s" % (name, commit))
    return True


def build(folder, build_dir, config):
    exe = os.path.join(folder, build_dir, config, "N64Recomp.exe")
    if os.path.isfile(exe):
        print("Ya compilado:", exe)
        return
    out = os.path.join(folder, build_dir)
    run("cmake", "-S", folder, "-B", out, "-A", "x64")
    run("cmake", "--build", out, "--config", config, "--target", "N64RecompCLI", "--parallel")
    if not os.path.isfile(exe):
        sys.exit("CMake termino pero no aparece " + exe)
    print("Compilado:", exe)


def build_n64recomp():
    folder = os.path.join(THIRD_PARTY, N64RECOMP[0])
    build(folder, "build", "Release")
    if os.path.isfile(os.path.join(folder, "build_dbg", "Debug", "N64Recomp.exe")):
        return
    # La de depuracion lleva el codigo original: se quita el parche y se vuelve a poner aunque falle
    apply_patch(folder, "--reverse")
    try:
        build(folder, "build_dbg", "Debug")
    finally:
        apply_patch(folder)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--compilar", action="store_true", help="compilar tambien N64Recomp (Windows, CMake y MSVC)")
    args = parser.parse_args()
    if args.compilar and os.name != "nt":
        sys.exit("--compilar necesita Windows: N64Recomp lleva cambios que usan windows.h")
    fetch(*IMGUI)
    own = fetch(*N64RECOMP)
    if args.compilar:
        if own:
            build_n64recomp()
        else:
            print("N64Recomp no se compila: la carpeta no la creo este script")


if __name__ == "__main__":
    main()
