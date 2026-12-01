"""Prepara third_party/openxr con las cabeceras y el cargador oficial de Khronos para el destino Meta Quest.

    python scripts/preparar_openxr.py            # descarga la version fijada y la comprueba
    python scripts/preparar_openxr.py --aar RUTA # usa un .aar ya descargado

Descarga `openxr_loader_for_android` de Maven Central (unos 4 MB), comprueba su SHA-256 contra el que publica
Maven y extrae solo lo necesario para arm64-v8a: include/ (cabeceras OpenXR) y lib/arm64-v8a/libopenxr_loader.so.
No toca el SDK ni el NDK de Android. third_party/ no va a Git: este script es lo que lo rehace.
"""
import argparse
import hashlib
import io
import os
import shutil
import sys
import urllib.request
import zipfile

VERSION = "1.1.65"
BASE = "https://repo1.maven.org/maven2/org/khronos/openxr/openxr_loader_for_android/%s/openxr_loader_for_android-%s.aar" % (VERSION, VERSION)
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TARGET = os.path.join(ROOT, "third_party", "openxr")


def fetch(url):
    request = urllib.request.Request(url, headers={"User-Agent": "n64recomp-setup"})
    with urllib.request.urlopen(request, timeout=120) as response:
        return response.read()


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--aar", help="usar este .aar en vez de descargarlo")
    args = parser.parse_args()
    if args.aar:
        data = open(args.aar, "rb").read()
    else:
        print("Descargando", BASE)
        data = fetch(BASE)
        expected = fetch(BASE + ".sha256").decode("ascii").split()[0].strip().lower()
        actual = hashlib.sha256(data).hexdigest()
        if actual != expected:
            sys.exit("El SHA-256 no coincide con el de Maven (%s != %s): no se usa" % (actual, expected))
        print("SHA-256 correcto (%d bytes)" % len(data))
    with zipfile.ZipFile(io.BytesIO(data)) as aar:
        names = aar.namelist()
        headers = [n for n in names if n.startswith("prefab/modules/headers/include/") and not n.endswith("/")]
        libraries = [n for n in names if n == "jni/arm64-v8a/libopenxr_loader.so"]
        if not headers or not libraries:
            sys.exit("El .aar no trae las cabeceras o la biblioteca arm64-v8a esperadas")
        if os.path.exists(TARGET):
            shutil.rmtree(TARGET)
        for name in headers:
            out = os.path.join(TARGET, "include", name.split("/include/", 1)[1])
            os.makedirs(os.path.dirname(out), exist_ok=True)
            with open(out, "wb") as f:
                f.write(aar.read(name))
        out = os.path.join(TARGET, "lib", "arm64-v8a", "libopenxr_loader.so")
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, "wb") as f:
            f.write(aar.read(libraries[0]))
        for name in names:
            if os.path.basename(name).upper().startswith(("LICENSE", "NOTICE")):
                with open(os.path.join(TARGET, os.path.basename(name)), "wb") as f:
                    f.write(aar.read(name))
    with open(os.path.join(TARGET, "VERSION.txt"), "w") as f:
        f.write("openxr_loader_for_android %s\n%s\n" % (VERSION, BASE))
    print("Listo: %d cabeceras y libopenxr_loader.so en %s" % (len(headers), TARGET))


if __name__ == "__main__":
    main()
