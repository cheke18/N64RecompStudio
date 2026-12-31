// Reconocimiento de libultra por firma sobre las instrucciones MIPS que hay en la RDRAM, no sobre el C generado.
//
// El exportador engancha las funciones del sistema (osCreateThread, osRecvMesg, osPiStartDma...) leyendo el texto de
// cada funcion recompilada. Si el juego carga su libultra en ejecucion (codigo comprimido, overlays) o el recompilador
// no la traduce, esa funcion corre en el interprete y nadie la engancha: el hilo no se crea, el mensaje no llega, y el
// juego acaba en un `eret` del propio libultra. Este reconocedor desensambla la funcion al entrar en ella el
// interprete, genera el mismo texto que el recompilador (`// 0xDIR: mnemonico   operandos`) y aplica las mismas firmas.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace n64sig {

struct Match {
    const char* name = nullptr;  // nombre de la funcion del runtime
    bool replaces = false;       // sustituye a la funcion (si no, solo la observa y esta sigue)
};

namespace detail {

inline const char* reg(uint32_t r) {
    static const char* const names[32] = { "$zero", "$at", "$v0", "$v1", "$a0", "$a1", "$a2", "$a3", "$t0", "$t1", "$t2", "$t3",
        "$t4", "$t5", "$t6", "$t7", "$s0", "$s1", "$s2", "$s3", "$s4", "$s5", "$s6", "$s7", "$t8", "$t9", "$k0", "$k1", "$gp",
        "$sp", "$fp", "$ra" };
    return names[r & 31u];
}

inline std::string hex(int32_t v, bool sign) {
    char text[24];
    if (sign && v < 0) std::snprintf(text, sizeof(text), "-0x%X", (unsigned)(-(int64_t)v));
    else std::snprintf(text, sizeof(text), "0x%X", (unsigned)v);
    return text;
}

// Una instruccion como la escribe N64Recomp: mnemonico en 12 columnas y los operandos
inline void format(uint32_t pc, uint32_t w, std::string& body, std::string& code) {
    const uint32_t op = w >> 26, rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, rd = (w >> 11) & 31u, sa = (w >> 6) & 31u, fn = w & 63u;
    const int32_t simm = static_cast<int16_t>(w & 0xFFFFu);
    const uint32_t uimm = w & 0xFFFFu;
    std::string mn, args;
    auto branch = [&](uint32_t from) { return hex(static_cast<int32_t>(from + 4u + static_cast<uint32_t>(simm * 4)), false); };
    auto mem = [&]() { return std::string(reg(rt)) + ", " + hex(simm, true) + "(" + reg(rs) + ")"; };
    auto three = [&](uint32_t a, uint32_t b, uint32_t c) { return std::string(reg(a)) + ", " + reg(b) + ", " + reg(c); };
    switch (op) {
    case 0:
        switch (fn) {
        case 0: mn = w == 0 ? "nop" : "sll"; if (w) args = std::string(reg(rd)) + ", " + reg(rt) + ", " + std::to_string(sa); break;
        case 2: mn = "srl"; args = std::string(reg(rd)) + ", " + reg(rt) + ", " + std::to_string(sa); break;
        case 3: mn = "sra"; args = std::string(reg(rd)) + ", " + reg(rt) + ", " + std::to_string(sa); break;
        case 4: mn = "sllv"; args = three(rd, rt, rs); break;
        case 6: mn = "srlv"; args = three(rd, rt, rs); break;
        case 7: mn = "srav"; args = three(rd, rt, rs); break;
        case 8: mn = "jr"; args = reg(rs); break;
        case 9: mn = "jalr"; args = std::string(reg(rd)) + ", " + reg(rs); break;
        case 12: mn = "syscall"; break;
        case 13: mn = "break"; args = std::to_string((w >> 6) & 0xFFFFFu); break;
        case 16: mn = "mfhi"; args = reg(rd); break;
        case 18: mn = "mflo"; args = reg(rd); break;
        case 24: mn = "mult"; args = std::string(reg(rs)) + ", " + reg(rt); break;
        case 25: mn = "multu"; args = std::string(reg(rs)) + ", " + reg(rt); break;
        case 26: mn = "div"; args = std::string("$zero, ") + reg(rs) + ", " + reg(rt); break;
        case 27: mn = "divu"; args = std::string("$zero, ") + reg(rs) + ", " + reg(rt); break;
        case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39: case 42: case 43: {
            static const char* const m[] = { "add", "addu", "sub", "subu", "and", "or", "xor", "nor", "", "", "slt", "sltu" };
            mn = m[fn - 32]; args = three(rd, rs, rt);
            break;
        }
        default: mn = "special" + std::to_string(fn); break;
        }
        break;
    case 1: mn = rt == 0 ? "bltz" : rt == 1 ? "bgez" : rt == 2 ? "bltzl" : rt == 3 ? "bgezl" : rt == 16 ? "bltzal" : rt == 17 ? "bgezal" : "regimm";
            args = std::string(reg(rs)) + ", " + branch(pc); break;
    case 2: case 3: mn = op == 2 ? "j" : "jal"; args = hex(static_cast<int32_t>(((pc + 4u) & 0xF0000000u) | ((w & 0x3FFFFFFu) << 2)), false); break;
    case 4: mn = "beq"; args = std::string(reg(rs)) + ", " + reg(rt) + ", " + branch(pc); break;
    case 5: mn = "bne"; args = std::string(reg(rs)) + ", " + reg(rt) + ", " + branch(pc); break;
    case 6: mn = "blez"; args = std::string(reg(rs)) + ", " + branch(pc); break;
    case 7: mn = "bgtz"; args = std::string(reg(rs)) + ", " + branch(pc); break;
    case 20: mn = "beql"; args = std::string(reg(rs)) + ", " + reg(rt) + ", " + branch(pc); break;
    case 21: mn = "bnel"; args = std::string(reg(rs)) + ", " + reg(rt) + ", " + branch(pc); break;
    case 22: mn = "blezl"; args = std::string(reg(rs)) + ", " + branch(pc); break;
    case 23: mn = "bgtzl"; args = std::string(reg(rs)) + ", " + branch(pc); break;
    case 8: case 9: case 10: case 11: {
        static const char* const m[] = { "addi", "addiu", "slti", "sltiu" };
        mn = m[op - 8]; args = std::string(reg(rt)) + ", " + reg(rs) + ", " + hex(simm, true);
        break;
    }
    case 12: case 13: case 14: {
        static const char* const m[] = { "andi", "ori", "xori" };
        mn = m[op - 12]; args = std::string(reg(rt)) + ", " + reg(rs) + ", " + hex(static_cast<int32_t>(uimm), false);
        break;
    }
    case 15: mn = "lui"; args = std::string(reg(rt)) + ", " + hex(static_cast<int32_t>(uimm), false); break;
    case 16:
        if (rs == 0) { mn = "mfc0"; args = std::string(reg(rt)) + ", $" + std::to_string(rd); }
        else if (rs == 4) { mn = "mtc0"; args = std::string(reg(rt)) + ", $" + std::to_string(rd); }
        else if (w == 0x42000018u) mn = "eret";
        else if (w == 0x42000002u) mn = "tlbwi";
        else mn = "cop0";
        break;
    case 32: mn = "lb"; args = mem(); break;
    case 33: mn = "lh"; args = mem(); break;
    case 34: mn = "lwl"; args = mem(); break;
    case 35: mn = "lw"; args = mem(); break;
    case 36: mn = "lbu"; args = mem(); break;
    case 37: mn = "lhu"; args = mem(); break;
    case 38: mn = "lwr"; args = mem(); break;
    case 40: mn = "sb"; args = mem(); break;
    case 41: mn = "sh"; args = mem(); break;
    case 42: mn = "swl"; args = mem(); break;
    case 43: mn = "sw"; args = mem(); break;
    case 46: mn = "swr"; args = mem(); break;
    case 47: mn = "cache"; args = hex(static_cast<int32_t>(rt), false) + ", " + hex(simm, true) + "(" + reg(rs) + ")"; break;
    default: mn = "op" + std::to_string(op); break;
    }
    char head[32];
    std::snprintf(head, sizeof(head), "// 0x%08X: ", pc);
    body += head;
    body += mn;
    if (!args.empty()) { body.append(mn.size() < 12 ? 12 - mn.size() : 1, ' '); body += args; }
    body += '\n';
    code += mn;
    if (!args.empty()) { code += ' '; code += args; }
    code += '\n';
}

// Expresion regular compilada una sola vez por patron (los patrones son literales: se compara su direccion)
inline const std::regex& re(const char* pattern) {
    static thread_local std::vector<std::pair<const char*, std::regex>> cache;
    for (auto& entry : cache) if (entry.first == pattern) return entry.second;
    cache.emplace_back(pattern, std::regex(pattern));
    return cache.back().second;
}

struct Text {
    std::string body, code;  // `body`: como el comentario del recompilador (12 columnas); `code`: operandos con un espacio
    size_t lines = 0, calls = 0;
    bool has(const char* pattern) const { return std::regex_search(code, re(pattern)); }
    bool hasBody(const char* pattern) const { return std::regex_search(body, re(pattern)); }
    bool find(const char* text) const { return body.find(text) != std::string::npos; }
};

}  // namespace detail

// Firmas (las mismas que aplica el exportador al C generado) de la funcion cuyo texto es `t`
// `module`: la funcion es de un modulo cargado en ejecucion (USO), donde los datos propios quedan por debajo de la base
inline Match recognise(const detail::Text& t, bool module = false) {
    Match out;
    const std::string& body = t.body;
    const std::string& code = t.code;
    std::smatch m;
    if (t.lines > 140 || t.lines < 4) return out;
    auto has = [&t](const char* pattern) { return t.has(pattern); };
    auto bodyHas = [&t](const char* pattern) { return t.hasBody(pattern); };
    auto replace = [&out](const char* name) { out.name = name; out.replaces = true; return out; };
    auto observe = [&out](const char* name) { out.name = name; out.replaces = false; return out; };

    // ---- osCreateThread: SR inicial 0xFF03 en el contexto del hilo, estado y banderas en 0x10 / 0x12
    if (t.lines <= 70 && has(R"((ori|addiu) \$\w+, \$\w+, 0xFF03\n)") && has(R"(sw \$\w+, 0x118\(\$)") && has(R"(sh \$\w+, 0x10\(\$)"))
        return observe("n64_on_os_create_thread");
    // La de depuracion comprueba los argumentos y arma el SR en pasos (0x003FFF01 y luego `| 2`)
    if (has(R"(ori \$\w+, \$\w+, 0xFF01\n)") && has(R"(sw \$\w+, 0x118\(\$)") && has(R"(sw \$\w+, 0x11C\(\$)") &&
        has(R"(sw \$\w+, 0x128\(\$)") && has(R"(sh \$\w+, 0x10\(\$)"))
        return observe("n64_on_os_create_thread");

    // ---- osCreateMesgQueue: hoja que deja las dos listas en __osThreadTail y los contadores a cero
    if (t.lines <= 12 && t.calls == 0 && has(R"(sw \$\w+, 0x0\(\$a0\)\n)") && has(R"(sw \$zero, 0x8\(\$a0\)\n)") &&
        has(R"(sw \$zero, 0xC\(\$a0\)\n)") && has(R"(sw \$a2, 0x10\(\$a0\)\n)") && has(R"(sw \$a1, 0x14\(\$a0\)\n)"))
        return observe("n64_on_os_create_mesg_queue");

    // ---- Mando
    {
        struct ContHook { const char* name; std::vector<const char*> needles; };
        static const std::vector<ContHook> contHooks = {
            { "n64_os_cont_init", { "addiu       $sp, $sp, -0x80", "0xA120", "sw          $a2, 0x88($sp)" } },
            { "n64_os_cont_start_read_data", { "addiu       $sp, $sp, -0x20", "slti        $at, $t1, 0x10", "addiu       $t7, $zero, 0xFF", "addiu       $t2, $zero, 0x1\n" } },
            { "n64_os_cont_get_read_data", { "lwl         $at, 0x0($t9)", "andi        $t3, $t2, 0xC0", "addiu       $a0, $a0, 0x6\n", "lbu         $t7, 0x" } },
        };
        for (const ContHook& ch : contHooks) {
            bool match = true;
            for (const char* needle : ch.needles) match = match && t.find(needle);
            if (match) return replace(ch.name);
        }
    }

    // ---- osPiStartDma: marco -0x28 con a0..a3 guardados, OSIoMesg 0xB / 0xC y argumentos 5..7 de la pila
    if (t.find("addiu       $sp, $sp, -0x28") && t.find("sw          $a0, 0x28($sp)") && t.find("sw          $a3, 0x34($sp)") &&
        !t.find("break       7") && t.find("$zero, 0xB\n") && t.find("$zero, 0xC\n") && t.find("0x38($sp)") && t.find("0x40($sp)"))
        return replace("n64_os_pi_start_dma");
    // osPiStartDma con marco pequeno (Aidyn Chronicles, A Bug's Life...)
    if (t.lines <= 90 && !t.find("break       7") && t.find("$zero, 0xB\n") && t.find("$zero, 0xC\n") &&
        std::regex_search(body, m, detail::re(R"(sh\s+\$\w+, 0x0\(\$(\w+)\))"))) {
        const std::string base = m[1].str();
        bool ok = body.find("sb          $a1, 0x2($" + base + ")") != std::string::npos;
        for (const char* offset : { "0x4", "0x8", "0xC", "0x10" }) {
            if (!ok) break;
            ok = std::regex_search(body, std::regex(std::string("sw\\s+\\$\\w+, ") + offset + "\\(\\$" + base + "\\)"));
        }
        if (ok) {
            std::set<std::string> stackArgs;
            const std::regex stackLoad(R"(lw\s+\$\w+, (0x(?:2|3)[0-9A-F])\(\$sp\))");
            for (std::sregex_iterator it(body.begin(), body.end(), stackLoad), end; it != end; ++it) stackArgs.insert((*it)[1].str());
            if (stackArgs.size() >= 3) return replace("n64_os_pi_start_dma");
        }
    }

    // ---- osRecvMesg / osSendMesg de IDO
    if (t.find("addiu       $sp, $sp, -0x28") && t.find("sw          $a0, 0x28($sp)") && t.find("sw          $a2, 0x30($sp)") &&
        t.find("break       7") && !t.find("slt         $at") && bodyHas(R"(lw\s+\$\w+, 0x8\(\$)") && bodyHas(R"(lw\s+\$\w+, 0xC\(\$)") &&
        bodyHas(R"(lw\s+\$\w+, 0x10\(\$)") && bodyHas(R"(lw\s+\$\w+, 0x14\(\$)"))
        return replace("n64_os_recv_mesg");
    // El marco y el `break 7` solos no bastan (un descifrado XOR de Banjo-Tooie los cumple): ademas debe leer
    // validCount, first, msgCount y el vector de mensajes de la cola
    if (t.find("addiu       $sp, $sp, -0x38") && t.find("sw          $a0, 0x38($sp)") && t.find("sw          $a2, 0x40($sp)") && t.find("break       7") &&
        bodyHas(R"(lw\s+\$\w+, 0x8\(\$(?!sp))") && bodyHas(R"(lw\s+\$\w+, 0xC\(\$(?!sp))") &&
        bodyHas(R"(lw\s+\$\w+, 0x10\(\$(?!sp))") && bodyHas(R"(lw\s+\$\w+, 0x14\(\$(?!sp))"))
        return replace("n64_os_send_mesg");

    // ---- send_display_list: spTask->state = 0 y envia MESG_START_GFX_SPTASK (0x67)
    if (t.find("addiu       $a1, $zero, 0x67") && has(R"(sw \$zero, 0x48\(\$)")) return observe("n64_on_send_display_list");

    // ---- osSetTimer (IDO)
    if (t.find("addiu       $sp, $sp, -0x20") && t.find("sw          $a2, 0x28($sp)") && t.find("sw          $a3, 0x2C($sp)") &&
        bodyHas(R"(sw\s+\$zero, 0x0\(\$t\d\))") && bodyHas(R"(sw\s+\$zero, 0x4\(\$t\d\))") && bodyHas(R"(lw\s+\$t\d, 0x3C\(\$sp\))") &&
        bodyHas(R"(sw\s+\$t\d, 0x18\(\$t\d\))") && bodyHas(R"(sw\s+\$t\d, 0x1C\(\$t\d\))"))
        return replace("n64_os_set_timer");

    // ---- Hilos de libultra (IDO)
    {
        const bool frame = t.lines < 130 && bodyHas(R"(addiu\s+\$sp, \$sp, -0x28)");
        auto b = [&](const char* p) { return bodyHas(p); };
        if (frame && t.lines > 20 && b(R"(sw\s+\$a0, 0x28\(\$sp\))") && !b(R"(\$a2, 0x30\(\$sp\))") && b(R"(lhu\s+\$\w+, 0x10\(\$)") &&
            b(R"(addiu\s+\$at, \$zero, 0x1\n)") && b(R"(addiu\s+\$at, \$zero, 0x8\n)") && b(R"(addiu\s+\$t\d, \$zero, 0x2\n)") &&
            b(R"(sh\s+\$t\d, 0x10\(\$)") && b(R"(slt\s+\$at, \$t\d, \$t\d)") && b(R"(lw\s+\$t\d, 0x4\(\$)"))
            return replace("n64_os_start_thread");
        if (frame && t.lines > 20 && b(R"(sw\s+\$a0, 0x28\(\$sp\))") && b(R"(sw\s+\$a1, 0x2C\(\$sp\))") && !b(R"(\$a2, 0x30\(\$sp\))") &&
            b(R"(sw\s+\$t\d, 0x4\(\$t\d\))") && b(R"(lhu\s+\$t\d, 0x10\(\$)") && b(R"(addiu\s+\$at, \$zero, 0x1\n)") && b(R"(slt\s+\$at, \$t\d, \$t\d)"))
            return replace("n64_os_set_thread_pri");
        if (t.lines > 8 && t.lines <= 26 && b(R"(addiu\s+\$t\d, \$zero, 0x2\n)") && b(R"(sh\s+\$t\d, 0x10\(\$t\d\))") &&
            b(module ? R"(lw\s+\$t\d, -?0x[0-9A-F]+\(\$t\d\))" : R"(lw\s+\$t\d, 0x[0-9A-F]+\(\$t\d\))") && !b(R"(\$a0, 0x\w+\(\$sp\))") && b(R"(jal[\s\S]*jal[\s\S]*jal)"))
            return replace("n64_os_yield_thread");
        if (t.lines >= 25 && t.lines <= 100 && b(R"(sw\s+\$a0, 0x(28|38)\(\$sp\))") && !b(R"(sw\s+\$a1, 0x(2C|3C)\(\$sp\))") &&
            b(R"(lhu\s+\$\w+, 0x10\(\$)") && !b(R"(slt\s+\$)") && !t.find("break ") && b(R"(jal[\s\S]*jal[\s\S]*jal)")) {
            if (b(R"(sh\s+\$\w+, 0x10\(\$)") && b(R"(addiu\s+\$at, \$zero, 0x2\n)") && b(R"(addiu\s+\$at, \$zero, 0x4\n)") && b(R"(addiu\s+\$at, \$zero, 0x8\n)"))
                return replace("n64_os_stop_thread");
            if (!b(R"(sh\s+\$\w+, 0x10\(\$)") && b(R"(addiu\s+\$at, \$zero, -0x1\n)") && b(R"(addiu\s+\$at, \$zero, 0x1\n)") && b(R"(lw\s+\$\w+, 0xC\(\$)"))
                return replace("n64_os_destroy_thread");
        }
        // osGetThreadPri / osGetThreadId con NULL: el runtime rellena el hilo actual y la funcion sigue
        if (t.lines <= 10 && b(R"(bne\s+\$a0, \$zero)") && b(R"(lui\s+\$a0, 0x8)") && b(R"(lw\s+\$a0, -?0x[0-9A-F]+\(\$a0\))") &&
            b(R"(lw\s+\$v0, 0x(4|14)\(\$a0\))"))
            return observe("n64_on_os_get_thread");
    }

    // ---- __osDisableInt / __osRestoreInt: hojas cortas sobre el registro Status ($12)
    if (t.lines <= 14 && !t.find("jal ") && has(R"(mtc0 \$\w+, \$12\n)") && has(R"(mfc0 \$\w+, \$12\n)")) {
        if (has(R"(andi \$v0, \$\w+, 0x1\n)")) return observe("n64_on_os_disable_int");
        if (has(R"(or \$\w+, \$\w+, \$a0\n)")) return observe("n64_on_os_restore_int");
    }
    // ---- osSetIntMask: devuelve la mascara anterior (Status 0xFF01 + la del MI) y pone la nueva
    if (t.lines >= 25 && t.lines <= 70 && !t.find("jal ") && has(R"(mtc0 \$\w+, \$12\n)") && has(R"(mfc0 \$\w+, \$12\n)") &&
        has(R"(andi \$v0, \$\w+, 0xFF01\n)") && has(R"(lui \$\w+, 0xA430\n)"))
        return observe("n64_on_os_set_int_mask");

    // ---- libultra de GCC: copia los argumentos con `addu` y reparte los registros de otra forma
    if (has(R"(addu \$s\d, \$a0, \$zero\n)")) {
        if (t.calls == 2 && t.lines <= 40 && has(R"(sll \$\w+, \$\w+, 3\n)") && std::regex_search(code, m, detail::re(R"(sw \$\w+, 0x0\(\$(\w+)\)\n)")) &&
            code.find(", 0x4($" + m[1].str() + ")") != std::string::npos && !has("break ") && !has(R"(lhu )"))
            return observe("n64_on_os_set_event_mesg");
        if (t.calls == 2 && t.lines <= 40 && std::regex_search(code, m, detail::re(R"(sh \$\w+, 0x2\(\$(\w+)\)\n)"))) {
            const std::string base = m[1].str();
            auto stores = [&](const char* field) { return std::regex_search(code, std::regex(std::string(R"(sw \$\w+, )") + field + R"(\(\$)" + base + R"(\))")); };
            if (stores("0x10") && stores("0x14")) return observe("n64_on_os_vi_set_event");
        }
        if (t.lines <= 60 && t.calls >= 1 && std::regex_search(code, m, detail::re(R"(sw \$zero, 0x0\(\$(\w+)\)\n)"))) {
            const std::string tm = m[1].str();
            auto stores = [&](const std::string& value, const char* field) { return code.find("sw " + value + ", " + field + "($" + tm + ")") != std::string::npos; };
            auto any = [&](const char* field) { return std::regex_search(code, std::regex(std::string(R"(sw \$\w+, )") + field + R"(\(\$)" + tm + R"(\))")); };
            if (stores("$zero", "0x4") && stores("$a2", "0x10") && stores("$a3", "0x14") && any("0x18") && any("0x1C")) return replace("n64_os_set_timer");
        }
        const bool state = has(R"(sh \$\w+, 0x10\(\$)");
        // Colas sin division (Mario Tennis): el indice circular se ajusta restando, asi que no hay `break 7`. osRecvMesg espera
        // con la cola vacia y avanza `first`; osSendMesg espera con ella llena y no lo toca (osJamMesg si, y no se toma)
        if (state && t.lines >= 30 && t.lines <= 120 && t.calls >= 3 && !has("break ") && has(R"(addiu \$\w+, \$zero, 0x8\n)") && has(R"(lw \$\w+, 0x14\(\$)"))
        {
            const bool first = has(R"(sw \$\w+, 0xC\(\$s\d\))");
            if (first && has(R"(lw (\$\w+), 0x8\(\$s\d\)\nbne \1, \$zero, )")) return replace("n64_os_recv_mesg");
            if (!first && has(R"(lw (\$\w+), 0x8\(\$s\d\)\nlw (\$\w+), 0x10\(\$s\d\)\nbne \1, \2, )")) return replace("n64_os_send_mesg");
        }
        if (t.lines >= 45 && t.calls >= 4 && state && has("break 7") && has(R"(addiu \$\w+, \$zero, 0x8\n)") && has("mfhi") &&
            has(R"(lw \$\w+, 0x10\(\$)") && has(R"(lw \$\w+, 0x14\(\$)")) {
            const bool full = has(R"(slt \$\w+, \$\w+, \$\w+\n)");
            const bool first = has(R"(sw \$\w+, 0xC\(\$(?!sp)\w+\))");
            if (!full && first) return replace("n64_os_recv_mesg");
            if (full && !first) return replace("n64_os_send_mesg");
            if (full) return replace("n64_os_jam_mesg");
            return out;
        }
        if (state && t.lines >= 30 && t.lines <= 70 && t.calls >= 3 && has(R"(lhu \$\w+, 0x10\(\$)") && !has(R"(slt \$)") && !has("break ") &&
            has(R"(addiu \$\w+, \$zero, 0x1\n)") && has(R"(addiu \$\w+, \$zero, 0x2\n)") && has(R"(addiu \$\w+, \$zero, 0x4\n)") &&
            has(R"(addiu \$\w+, \$zero, 0x8\n)") && !has(R"(sw \$\w+, 0x4\(\$(?!sp)\w+\))"))
            return replace("n64_os_stop_thread");
        // osDestroyThread: saca el hilo de su cola y de la lista de activos sin escribir su estado. Sin el, el hilo del
        // rotulo de carga de NFL Quarterback Club seguia vivo, el partido se cargaba encima y con la prioridad que quedaba
        // en esa memoria no soltaba el turno (pantalla negra y sin sonido al empezar)
        if (!state && t.lines >= 30 && t.lines <= 70 && t.calls >= 3 && !has("break ") && !has(R"(slt \$)") && has(R"(lhu \$\w+, 0x10\(\$)") &&
            has(R"(addiu \$\w+, \$zero, 0x1\n)") && !has(R"(addiu \$\w+, \$zero, 0x[248]\n)") && has(R"(lw \$\w+, 0x8\(\$)") &&
            has(R"(lw \$\w+, 0xC\(\$)") && has(R"(sw \$\w+, 0xC\(\$)"))
            return replace("n64_os_destroy_thread");
        if (state && t.lines >= 25 && t.calls >= 3 && has(R"(lhu \$\w+, 0x10\(\$)") && has(R"(slt \$\w+, \$\w+, \$\w+\n)") &&
            has(R"(addiu \$\w+, \$zero, 0x1\n)") && has(R"(addiu \$\w+, \$zero, 0x2\n)") && !has("break ")) {
            const bool storesPriority = has(R"(sw \$\w+, 0x4\(\$(?!sp)\w+\))");
            if (!storesPriority && has(R"(addiu \$\w+, \$zero, 0x8\n)") && !has(R"(addiu \$\w+, \$zero, 0x4\n)")) return replace("n64_os_start_thread");
            if (storesPriority && !has(R"(addiu \$\w+, \$zero, 0x8\n)")) return replace("n64_os_set_thread_pri");
        }
    }

    // ---- osSetEventMesg / osViSetEvent de IDO (marco -0x28, sin $a3)
    if (t.find("addiu       $sp, $sp, -0x28") && t.find("sw          $a2, 0x30($sp)") && !t.find("$a3") && !t.find("break       7")) {
        if (bodyHas(R"(sll\s+\$t\d, \$t\d, 3\n)") && bodyHas(R"(sw\s+\$t\d, 0x0\(\$t\d\))") && bodyHas(R"(sw\s+\$t\d, 0x4\(\$t\d\))"))
            return observe("n64_on_os_set_event_mesg");
        if (bodyHas(R"(sw\s+\$t\d, 0x10\(\$t\d\))") && bodyHas(R"(sw\s+\$t\d, 0x14\(\$t\d\))") && bodyHas(R"(sh\s+\$t\d, 0x2\(\$t\d\))"))
            return observe("n64_on_os_vi_set_event");
    }
    // osViSetEvent con cualquier marco de pila (Banjo-Tooie y otros usan 0x18)
    if (t.lines <= 45 && t.calls == 2 && !t.find("$a3") && !t.find("break")) {
        static const std::regex enter(R"(addiu \$sp, \$sp, -0x([0-9A-F]+))"), load(R"((?:lw|lh|lhu) \$(\w+), 0x([0-9A-F]+)\(\$sp\))"),
            store(R"((sw|sh) \$(\w+), 0x([0-9A-F]+)\(\$(\w+)\))");
        long frameSize = -1;
        std::map<std::string, long> source;
        bool saved[3] = {}, queue = false, message = false, retraces = false;
        size_t at = 0;
        while (at < code.size()) {
            const size_t end = code.find('\n', at);
            const std::string line = code.substr(at, end - at);
            at = end + 1;
            std::smatch lm;
            if (frameSize < 0) { if (std::regex_match(line, lm, enter)) frameSize = std::stol(lm[1].str(), nullptr, 16); continue; }
            if (std::regex_match(line, lm, load)) { source[lm[1].str()] = std::stol(lm[2].str(), nullptr, 16); continue; }
            if (!std::regex_match(line, lm, store)) continue;
            const std::string value = lm[2].str(), baseReg = lm[4].str();
            const long offset = std::stol(lm[3].str(), nullptr, 16);
            if (baseReg == "sp") {
                for (int i = 0; i < 3; ++i)
                    if (lm[1].str() == "sw" && value == "a" + std::to_string(i) && offset == frameSize + i * 4) saved[i] = true;
                continue;
            }
            const auto from = source.find(value);
            if (from == source.end()) continue;
            if (lm[1].str() == "sw" && offset == 0x10 && from->second == frameSize) queue = true;
            if (lm[1].str() == "sw" && offset == 0x14 && from->second == frameSize + 4) message = true;
            if (lm[1].str() == "sh" && offset == 0x2 && (from->second == frameSize + 8 || from->second == frameSize + 10)) retraces = true;
        }
        if (saved[0] && saved[1] && saved[2] && queue && message && retraces) return observe("n64_on_os_vi_set_event");
    }
    return out;
}

// Desensambla desde `vram` (hasta el `jr $ra` final de la funcion o 160 instrucciones) y reconoce la funcion.
// `fetch(pc, word)` lee una instruccion de la RDRAM
template <class Fetch>
inline Match classify(Fetch&& fetch, uint32_t vram, bool module = false) {
    detail::Text t;
    uint32_t farthest = 0;
    for (uint32_t i = 0; i < 160u; ++i) {
        uint32_t w = 0;
        if (!fetch(vram + i * 4u, w)) break;
        detail::format(vram + i * 4u, w, t.body, t.code);
        ++t.lines;
        const uint32_t op = w >> 26;
        if (op == 3u) ++t.calls;
        if (op == 1u || (op >= 4u && op <= 7u) || (op >= 20u && op <= 23u)) {
            const int32_t distance = static_cast<int16_t>(w & 0xFFFFu);
            if (distance > 0) farthest = (std::max)(farthest, i + 1u + static_cast<uint32_t>(distance));
        }
        // Un bucle sin salida (el hilo de los gestores de libultra) acaba en un salto hacia atras: sin parar ahi se leia la
        // funcion siguiente y se confundia con ella (el gestor del cartucho pasaba por osJamMesg)
        const bool loopsBack = (op == 2u && ((w & 0x03FFFFFFu) << 2) <= ((vram + i * 4u) & 0x0FFFFFFFu)) ||
                               ((w >> 16) == 0x1000u && static_cast<int16_t>(w & 0xFFFFu) < 0);
        if ((w == 0x03E00008u || loopsBack) && i >= farthest) {  // fin de la rutina y su hueco de retardo
            uint32_t slot = 0;
            if (fetch(vram + (i + 1u) * 4u, slot)) {
                detail::format(vram + (i + 1u) * 4u, slot, t.body, t.code);
                ++t.lines;
                if ((slot >> 26) == 3u) ++t.calls;
            }
            break;
        }
    }
    return recognise(t, module);
}

}  // namespace n64sig
