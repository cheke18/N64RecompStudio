"""Prueba de arranque por lotes en un dispositivo: instalar el APK, abrirlo, mirar logcat y desinstalar.

    python scripts/probar_apks_tablet.py --serie R52Y504ZK0N              # los APK anotados en lote_apk.jsonl
    python scripts/probar_apks_tablet.py --serie R52Y504ZK0N --seguir     # a la vez que compilar_catalogo.py
    python scripts/probar_apks_tablet.py --serie R52Y504ZK0N --informe    # solo regenerar compatibilidad_apk.md

Solo toca el dispositivo indicado y los paquetes com.n64recomp.*. No desbloquea la pantalla ni toca nada fuera del
juego: si la tablet se bloquea, se detiene. Es reanudable (build/Release/lote_tablet.jsonl). Los juegos que ya
estaban instalados al empezar se vuelven a instalar al final con su APK nuevo.
"""
import argparse
import io
import json
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RELEASE = os.path.join(ROOT, "build", "Release")
APK_OUT = os.path.join(RELEASE, "apk_out")
BUILDS = os.path.join(RELEASE, "lote_apk.jsonl")
TESTS = os.path.join(RELEASE, "lote_tablet.jsonl")
BEFORE = os.path.join(RELEASE, "lote_instalados.json")
REPORT = os.path.join(ROOT, "compatibilidad_apk.md")
CRASH = re.compile(r"Fatal signal|SIGSEGV|SIGBUS|detenido por senal|FATAL EXCEPTION|has died|Process .* has crashed")
# El runtime atrapa los fallos del codigo del juego y sigue abierto: lo dice en su linea de estado (fault=1)
FAULT = re.compile(r"STATUS: entry=0x[0-9A-F]+ cpuRun=\d fault=1")


# La pantalla que el port pinta mientras el juego no ha dibujado nada: fondo y barra de arranque
BOOT_SCREEN = ((35, 25, 20), (70, 50, 40), (112, 212, 56))


def find_adb():
    sdk = None
    props = os.path.join(ROOT, "templates", "android_ndk", "local.properties")
    if os.path.exists(props):
        with open(props, encoding="utf-8", errors="replace") as f:
            m = re.search(r"^sdk\.dir=(.+)$", f.read(), re.M)
            sdk = m.group(1).strip().replace("\\:", ":").replace("\\\\", "\\") if m else None
    adb = os.path.join(sdk or os.environ.get("ANDROID_HOME", ""), "platform-tools", "adb.exe")
    return adb if os.path.exists(adb) else "adb"


class Device:
    def __init__(self, adb, serial):
        self.base = [adb, "-s", serial]

    def run(self, *args, timeout=120):
        try:
            p = subprocess.run(self.base + list(args), capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return -999, "TIEMPO AGOTADO"
        return p.returncode, (p.stdout + p.stderr).decode("utf-8", "replace")

    def shell(self, command, timeout=60):
        return self.run("shell", command, timeout=timeout)[1]

    def front(self):
        m = re.search(r"topResumedActivity=.*? ([\w.]+)/", self.shell("dumpsys activity activities | grep -m1 topResumedActivity"))
        return m.group(1) if m else ""

    def locked(self):
        text = self.shell("dumpsys window | grep -E 'mDreamingLockscreen|mShowingLockscreen|isKeyguardShowing'")
        return bool(re.search(r"(mDreamingLockscreen|mShowingLockscreen|isKeyguardShowing)=true", text))

    def wake(self):
        # Solo enciende la pantalla y cuenta como actividad (evita que se apague entre juegos); no desbloquea
        self.shell("input keyevent KEYCODE_WAKEUP")

    def packages(self):
        return sorted(re.findall(r"package:(com\.n64recomp\.[\w]+)", self.shell("pm list packages com.n64recomp")))

    def picture(self, keep=None):
        """Que hay en la zona del juego: "juego" (algo dibujado), "negro", "arranque" (la pantalla con barra que el port
        pinta mientras el juego no ha dibujado nada), "ruido" (memoria sin inicializar mostrada como imagen) o None si
        no se puede saber. `keep`: ruta donde dejar una miniatura (si no, la captura no se guarda)."""
        try:
            from PIL import Image
        except ImportError:
            return None
        p = subprocess.run(self.base + ["exec-out", "screencap", "-p"], capture_output=True, timeout=60)
        try:
            image = Image.open(io.BytesIO(p.stdout)).convert("RGB")
        except Exception:
            return None
        w, h = image.size
        if keep:
            image.resize((w // 6, h // 6)).save(keep, quality=70)
        # El centro de la imagen 4:3, sin los controles tactiles de los lados ni la barra inferior
        center = image.crop((int(w * 0.28), int(h * 0.12), int(w * 0.72), int(h * 0.70))).resize((160, 100), Image.NEAREST)
        colors = center.getcolors(160 * 100)
        total = 160 * 100
        if sum(n for n, c in colors if max(c) <= 28) > total * 0.98:
            return "negro"
        # La pantalla de arranque del port es casi toda de un marron muy oscuro (35, 25, 20) con una barra
        if sum(n for n, c in colors if all(20 <= v <= 50 for v in c) and c[0] >= c[2]) > total * 0.8:
            return "arranque"
        pixels = center.load()
        jumps = sum(1 for y in range(100) for x in range(159)
                    if sum(abs(pixels[x, y][i] - pixels[x + 1, y][i]) for i in range(3)) > 90)
        if jumps > 159 * 100 * 0.4:
            return "ruido"
        return "juego"


def package_of(gid):
    # Igual que el exportador (sanitizeIdentifier): solo letras y numeros en minusculas
    return "com.n64recomp." + ("".join(c.lower() for c in gid if c.isalnum()) or "game")


def read_lines(path, key):
    out = {}
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                try:
                    r = json.loads(line)
                    out[r[key]] = r
                except (ValueError, KeyError):
                    pass
    return out


def analyse(log):
    """Lo que dice el registro del juego sobre fotogramas, velocidad y audio."""
    frames = [(int(v), int(t)) for v, t in re.findall(r"RCP Frame #\d+ \([^)]*\): dl=\S+ tris=\d+ batches=\d+ vtx=(\d+) lit=\d+ mtx=\d+ zbTris=\d+ cullTris=\d+ texTris=(\d+)", log)]
    numbers = re.findall(r"RCP Frame #(\d+)", log)
    fps = re.findall(r"PERF juego=([0-9.]+)", log)
    audio = re.findall(r"PERF audio: ([0-9]+) tareas.*?entrada ([0-9]+)", log)
    return {
        "cuadros": max((int(n) for n in numbers), default=0),
        "tresd": any(v > 0 for v, _ in frames),
        "fps": float(fps[-1]) if fps else None,
        "audio": any(int(a) > 0 or int(b) > 0 for a, b in audio) if audio else ("AAudio: flujo abierto" in log),
        "tareas_rsp": "Tarea RSP #1:" in log,
    }


def test(device, apk, package, seconds, captures=None):
    r = {"apk": os.path.basename(apk), "paquete": package}
    device.wake()
    if device.locked():
        r["estado"] = "bloqueada"
        return r
    code, out = device.run("install", "-r", apk, timeout=120)
    if "Success" not in out and code != -999:
        device.run("uninstall", package)
        code, out = device.run("install", apk, timeout=120)
    if "Success" not in out:
        r["estado"] = "no instala"
        r["bloqueo"] = code == -999  # la instalacion no termina: un dialogo de Play Protect espera respuesta en la tablet
        r["detalle"] = out.strip().splitlines()[-1][:200] if out.strip() else str(code)
        return r
    try:
        device.shell("logcat -c")
        device.wake()
        device.shell("monkey -p %s -c android.intent.category.LAUNCHER 1" % package)
        time.sleep(seconds)
        front = device.front()
        pid = device.shell("pidof %s" % package).strip()
        keep = os.path.join(captures, os.path.basename(apk)[:-4] + ".jpg") if captures else None
        screen = device.picture(keep) if front == package else None
        picture = None if screen is None else screen == "juego"
        log = device.run("logcat", "-d", "-v", "brief", "-s", "N64RecompPort", "DEBUG", "libc", "AndroidRuntime", "ActivityManager", timeout=60)[1]
        # ActivityManager y libc hablan de todo el sistema: solo cuentan las lineas de este juego
        own = [l for l in log.splitlines() if CRASH.search(l) and (package in l or "N64RecompPort" in l or "DEBUG" in l or "libc" in l or "AndroidRuntime" in l)]
        r.update(analyse(log))
        r["imagen"] = picture
        r["pantalla"] = screen
        r["vivo"] = bool(pid)
        r["fallo_cpu"] = bool(FAULT.search(log))
        if own or not pid:
            r["estado"] = "se cierra"
            detail = own[0] if own else "el proceso no sigue vivo"
            signal = re.search(r"signal \d+ \(\w+\).*", log) or re.search(r"senal \d+.*", log)
            r["detalle"] = (signal.group(0) if signal else detail)[:200]
        elif front != package:
            r["estado"] = "bloqueada" if device.locked() else "no queda en primer plano"
        elif r["fallo_cpu"]:
            r["estado"] = "fallo del juego"
            r["detalle"] = "el hilo principal se detuvo por un fallo de memoria (la app sigue abierta)"
        else:
            r["estado"] = "abre"
    finally:
        device.shell("am force-stop %s" % package)
        device.run("uninstall", package)
    return r


def verdict(t):
    if t.get("estado") != "abre":
        return t.get("estado", "sin probar")
    if t.get("pantalla") == "ruido":
        return "imagen corrupta (ruido)"
    if t.get("tresd") and t.get("imagen") is not False:
        return "3D"
    if t.get("imagen"):
        return "imagen 2D"
    if t.get("cuadros"):
        return "dibuja, pantalla negra"
    return "abierta sin fotogramas"


def report(seconds, serial_model):
    builds = read_lines(BUILDS, "rom")
    tests = read_lines(TESTS, "apk")
    rows, count = [], {}
    for rom in sorted(builds, key=str.lower):
        b = builds[rom]
        t = tests.get(b.get("apk"), {}) if b.get("ok") else {}
        state = verdict(t) if b.get("ok") else "no compila (%s)" % b.get("etapa", "?")
        count[state] = count.get(state, 0) + 1
        cover = "%.2f %%" % (100.0 * (b["total"] - b["sin_cubrir"]) / b["total"]) if b.get("total") else "-"
        notes = []
        if t.get("detalle"):
            notes.append(t["detalle"])
        if not b.get("ok"):
            notes += b.get("error", [])[:1]
        if t.get("estado") == "abre" and not t.get("audio"):
            notes.append("sin audio en esos segundos")
        if b.get("ok") and not b.get("gancho_vi"):
            notes.append("sin gancho osViSetEvent")
        fps = "-" if t.get("fps") is None else "%.0f" % t["fps"]
        text = " / ".join(notes).replace("|", "/").replace("\n", " ")[:160]
        rows.append("| %s | %s | %s | %s | %s | %s | %s |" % (rom.replace("|", "/"), b.get("apk", "-") if b.get("ok") else "-", cover, state,
                                                              fps, "%.1f" % b["apk_mb"] if b.get("apk_mb") else "-", text))
    compiled = sum(1 for b in builds.values() if b.get("ok"))
    tested = sum(1 for b in builds.values() if b.get("ok") and tests.get(b.get("apk"), {}).get("estado") not in (None, "bloqueada"))
    size = sum(b.get("apk_mb", 0) for b in builds.values() if b.get("ok")) / 1024
    lines = ["# Compatibilidad de los APK del catalogo", "",
             "Generado por `scripts/probar_apks_tablet.py` el %s en %s." % (time.strftime("%Y-%m-%d %H:%M"), serial_model), "",
             "**Que se comprueba:** cada APK se instala, se abre %d segundos sin tocar nada, se lee su `logcat` y se desinstala. "
             "No prueba que el juego se pueda jugar: solo que arranca, si se cierra y que dibuja en ese tiempo." % seconds, "",
             "- ROM del catalogo: %d. APK compilados: %d (%.2f GB en `build/Release/apk_out`). Probados en el dispositivo: %d." % (len(builds), compiled, size, tested),
             "", "| Resultado | Juegos |", "|---|---|"]
    lines += ["| %s | %d |" % (k, v) for k, v in sorted(count.items(), key=lambda kv: -kv[1])]
    lines += ["", "- **3D**: transforma vertices y la imagen no esta en negro. **imagen 2D**: se ve algo sin geometria 3D todavia (logotipos, pantallas fijas).",
              "- **se cierra**: el proceso muere o un hilo del juego se detiene por un fallo. **fallo del juego**: se detiene el hilo principal y la app queda abierta.",
              "- **imagen corrupta (ruido)**: la pantalla muestra memoria sin inicializar (el juego aun no ha dibujado nada util).",
              "- **dibuja, pantalla negra**: envia cuadros pero a los %d segundos la imagen esta en negro (puede ser una carga o un fundido)." % seconds,
              "- **abierta sin fotogramas**: sigue abierta pero el juego no ha enviado ninguna lista grafica (el port muestra su pantalla de arranque, con una barra).",
              "- *Cobertura*: funciones del juego que en el APK estan en C, en el runtime, interpretadas o son de hardware sin efecto en Android.",
              "- *FPS*: cuadros del juego por segundo en la ultima medida (a los 5 s).", "",
              "**Cierres:** %d juegos se cerraron o se detuvieron por un fallo de memoria en esos %d segundos." %
              (count.get("se cierra", 0) + count.get("fallo del juego", 0), seconds), "",
              "**Limites de la prueba:** 8 segundos sin tocar nada no bastan para llegar al menu de muchos juegos, y la prueba no ve el audio ni el control. "
              "El resultado es el de una sola ejecucion. Una vez, `Command and Conquer 3D` se cerro y en dos pruebas siguientes no; el resto no cambio entre pasadas. "
              "Si Google Play Protect muestra su dialogo en la tablet, las instalaciones se quedan esperando una respuesta: el script se detiene y se reanuda donde estaba.", "",
              "| ROM | APK | Cobertura | Resultado | FPS | MB | Notas |", "|---|---|---|---|---|---|---|"]
    lines += rows
    with open(REPORT, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--serie", required=True, help="numero de serie del dispositivo (adb devices)")
    parser.add_argument("--segundos", type=int, default=8)
    parser.add_argument("--solo", help="solo las ROM cuyo nombre contenga este texto")
    parser.add_argument("--seguir", action="store_true", help="esperar a los APK que vaya dejando compilar_catalogo.py")
    parser.add_argument("--rehacer", action="store_true")
    parser.add_argument("--informe", action="store_true")
    parser.add_argument("--capturas", help="carpeta donde guardar una miniatura de cada juego")
    args = parser.parse_args()
    adb = find_adb()
    device = Device(adb, args.serie)
    model = device.shell("getprop ro.product.model").strip()
    android = device.shell("getprop ro.build.version.release").strip()
    name = "%s (Android %s)" % (model, android)
    if args.informe:
        print(report(args.segundos, name))
        return
    if device.run("get-state")[1].strip() != "device":
        sys.exit("El dispositivo %s no esta disponible" % args.serie)
    if re.search(r"Quest|Oculus", model, re.I):
        sys.exit("%s es un visor: no se usa para esta prueba" % model)
    if os.path.exists(BEFORE):
        with open(BEFORE, encoding="utf-8") as f:
            installed = json.load(f)
    else:
        installed = device.packages()
        with open(BEFORE, "w", encoding="utf-8") as f:
            json.dump(installed, f)
    print("Dispositivo: %s. Juegos instalados antes: %s" % (name, ", ".join(installed) or "ninguno"), flush=True)

    if args.capturas:
        os.makedirs(args.capturas, exist_ok=True)
    done = {} if args.rehacer else read_lines(TESTS, "apk")
    blocked = stuck = 0
    last_activity = time.time()
    finished = os.path.join(RELEASE, "lote_apk.fin")
    while True:
        pending = [b for b in read_lines(BUILDS, "rom").values()
                   if b.get("ok") and b["apk"] not in done and os.path.exists(os.path.join(APK_OUT, b["apk"]))
                   and (not args.solo or args.solo.lower() in b["rom"].lower())]
        if not pending:
            if not args.seguir or os.path.exists(finished) or time.time() - last_activity > 3600:
                break
            device.wake()
            time.sleep(25)
            continue
        for b in pending:
            r = test(device, os.path.join(APK_OUT, b["apk"]), package_of(b["id"]), args.segundos, args.capturas)
            r["rom"] = b["rom"]
            last_activity = time.time()
            if r["estado"] == "bloqueada":
                blocked += 1
                print("La tablet esta bloqueada (%d/3): desbloqueala para continuar" % blocked, flush=True)
                if blocked >= 3:
                    sys.exit("DETENIDO: pantalla bloqueada. Vuelve a ejecutar el script para continuar donde se quedo.")
                time.sleep(60)
                break
            blocked = 0
            if r.get("bloqueo"):
                stuck += 1
                if stuck >= 2:
                    sys.exit("DETENIDO: la instalacion no termina. Mira si la tablet muestra un dialogo de Play Protect "
                             "y responde en ella; luego vuelve a ejecutar el script para continuar donde se quedo.")
                continue  # sin anotar: se repetira
            stuck = 0
            done[b["apk"]] = r
            with open(TESTS, "a", encoding="utf-8") as f:
                f.write(json.dumps(r, ensure_ascii=False) + "\n")
            print("%d %s %s: %s %s" % (len(done), b["apk"], b["rom"], verdict(r), r.get("detalle", "")), flush=True)
            if len(done) % 10 == 0:
                report(args.segundos, name)

    # Dejar instalados los juegos que ya estaban
    builds = read_lines(BUILDS, "rom").values()
    for package in installed:
        apk = next((os.path.join(APK_OUT, b["apk"]) for b in sorted(builds, key=lambda b: b.get("apk", ""))
                    if b.get("ok") and package_of(b["id"]) == package and os.path.exists(os.path.join(APK_OUT, b["apk"]))), None)
        if apk:
            print("Reinstalando %s: %s" % (package, device.run("install", "-r", apk, timeout=240)[1].strip().splitlines()[-1]), flush=True)
    print("FIN:", report(args.segundos, name), flush=True)


if __name__ == "__main__":
    main()
