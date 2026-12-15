"""Muestrea el RIP de cada hilo de un proceso y lo resuelve con un .map de MSVC.

Para ver donde gira o se queda un juego: en el proyecto _dbg anadir `target_link_options(game PRIVATE /MAP /DEBUG)` al
CMakeLists.txt, compilar, ejecutar el .exe y lanzar
    python scripts/muestrear_hilos.py <JUEGO.exe> <ruta al JUEGO.map> [muestras] [--pila]
Con --pila anade las direcciones del .exe que hay en la pila de cada hilo (de la mas reciente a la mas antigua): sirve
cuando todos esperan dentro de Windows (interbloqueos). Es un barrido de la pila: puede incluir restos viejos.
Un hilo que cae siempre en la misma func_XXXXXXXX es el bucle; ?renderFrame / $R... son hilos de espera del sistema."""
import ctypes, ctypes.wintypes as wt, sys, re, time, bisect, subprocess

stack = "--pila" in sys.argv
args = [a for a in sys.argv[1:] if a != "--pila"]
exe, mapfile = args[0], args[1]
samples = int(args[2]) if len(args) > 2 else 6
k32 = ctypes.WinDLL("kernel32", use_last_error=True)

TH32CS_SNAPTHREAD = 4
class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ThreadID", wt.DWORD), ("th32OwnerProcessID", wt.DWORD),
                ("tpBasePri", wt.LONG), ("tpDeltaPri", wt.LONG), ("dwFlags", wt.DWORD)]

class M128A(ctypes.Structure):
    _fields_ = [("Low", ctypes.c_ulonglong), ("High", ctypes.c_longlong)]

class CONTEXT(ctypes.Structure):
    _pack_ = 16
    _fields_ = [("P1Home", ctypes.c_ulonglong), ("P2Home", ctypes.c_ulonglong), ("P3Home", ctypes.c_ulonglong),
                ("P4Home", ctypes.c_ulonglong), ("P5Home", ctypes.c_ulonglong), ("P6Home", ctypes.c_ulonglong),
                ("ContextFlags", wt.DWORD), ("MxCsr", wt.DWORD),
                ("SegCs", wt.WORD), ("SegDs", wt.WORD), ("SegEs", wt.WORD), ("SegFs", wt.WORD), ("SegGs", wt.WORD), ("SegSs", wt.WORD),
                ("EFlags", wt.DWORD),
                ("Dr0", ctypes.c_ulonglong), ("Dr1", ctypes.c_ulonglong), ("Dr2", ctypes.c_ulonglong), ("Dr3", ctypes.c_ulonglong),
                ("Dr6", ctypes.c_ulonglong), ("Dr7", ctypes.c_ulonglong),
                ("Rax", ctypes.c_ulonglong), ("Rcx", ctypes.c_ulonglong), ("Rdx", ctypes.c_ulonglong), ("Rbx", ctypes.c_ulonglong),
                ("Rsp", ctypes.c_ulonglong), ("Rbp", ctypes.c_ulonglong), ("Rsi", ctypes.c_ulonglong), ("Rdi", ctypes.c_ulonglong),
                ("R8", ctypes.c_ulonglong), ("R9", ctypes.c_ulonglong), ("R10", ctypes.c_ulonglong), ("R11", ctypes.c_ulonglong),
                ("R12", ctypes.c_ulonglong), ("R13", ctypes.c_ulonglong), ("R14", ctypes.c_ulonglong), ("R15", ctypes.c_ulonglong),
                ("Rip", ctypes.c_ulonglong),
                ("Flt", ctypes.c_ubyte * 512),
                ("VectorRegister", M128A * 26), ("VectorControl", ctypes.c_ulonglong),
                ("DebugControl", ctypes.c_ulonglong), ("LastBranchToRip", ctypes.c_ulonglong), ("LastBranchFromRip", ctypes.c_ulonglong),
                ("LastExceptionToRip", ctypes.c_ulonglong), ("LastExceptionFromRip", ctypes.c_ulonglong)]

CONTEXT_CONTROL = 0x100001
k32.OpenThread.restype = wt.HANDLE
k32.OpenThread.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.SuspendThread.argtypes = [wt.HANDLE]
k32.ResumeThread.argtypes = [wt.HANDLE]
k32.GetThreadContext.argtypes = [wt.HANDLE, ctypes.c_void_p]
k32.OpenProcess.restype = wt.HANDLE
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p]

# pid
out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + exe.replace("\\", "/").split("/")[-1], "/FO", "CSV", "/NH"], capture_output=True, text=True, errors="replace").stdout
pid = int(out.split(",")[1].strip('"'))

# map: simbolos con direccion "Rva+Base" y preferred load address
syms = []
base = None
for line in open(mapfile, encoding="utf-8", errors="replace"):
    m = re.search(r"Preferred load address is ([0-9a-fA-F]+)", line)
    if m:
        base = int(m.group(1), 16)
    m = re.match(r"\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{8,16})\s", line)
    if m:
        syms.append((int(m.group(2), 16), m.group(1)))
syms.sort()
addrs = [a for a, _ in syms]

# modulo base en runtime
class MODULEENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD), ("GlblcntUsage", wt.DWORD),
                ("ProccntUsage", wt.DWORD), ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD), ("hModule", wt.HMODULE),
                ("szModule", ctypes.c_char * 256), ("szExePath", ctypes.c_char * 260)]
snap = k32.CreateToolhelp32Snapshot(0x8 | 0x10, pid)
me = MODULEENTRY32(); me.dwSize = ctypes.sizeof(me)
runtime_base = None
if k32.Module32First(snap, ctypes.byref(me)):
    runtime_base = me.modBaseAddr
    runtime_size = me.modBaseSize
k32.CloseHandle(snap)
delta = runtime_base - base

def resolve(rip):
    i = bisect.bisect_right(addrs, rip - delta) - 1
    return syms[i][1] + "+0x%x" % (rip - delta - syms[i][0]) if i >= 0 else hex(rip)

process = k32.OpenProcess(0x10, False, pid)  # PROCESS_VM_READ

def callers(rsp, limit=14):
    words = (ctypes.c_ulonglong * 2048)()
    got = ctypes.c_size_t()
    size = ctypes.sizeof(words)
    while size >= 256 and not k32.ReadProcessMemory(process, rsp, words, size, ctypes.byref(got)):
        size //= 2  # cerca del final de la pila no se puede leer todo
    found = [w for w in words[:got.value // 8] if runtime_base <= w < runtime_base + runtime_size]
    names = []
    for w in found:
        name = resolve(w)
        if not names or names[-1] != name:
            names.append(name)
    return names[:limit]

def tids():
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    te = THREADENTRY32(); te.dwSize = ctypes.sizeof(te)
    res = []
    ok = k32.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            res.append(te.th32ThreadID)
        ok = k32.Thread32Next(snap, ctypes.byref(te))
    k32.CloseHandle(snap)
    return res

for s in range(samples):
    print("--- muestra", s)
    for t in tids():
        h = k32.OpenThread(0x1F, False, t)
        if not h:
            continue
        k32.SuspendThread(h)
        ctx = CONTEXT(); ctx.ContextFlags = CONTEXT_CONTROL
        if k32.GetThreadContext(h, ctypes.byref(ctx)):
            print("tid %6d rip=%s" % (t, resolve(ctx.Rip)))
            if stack:
                for name in callers(ctx.Rsp):
                    print("           " + name)
        k32.ResumeThread(h)
        k32.CloseHandle(h)
    time.sleep(0.4)
