#include "gameshark.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>

namespace gameshark {
namespace {

constexpr size_t kMaxCheats = 512;

std::vector<Cheat> g_cheats;
std::unique_ptr<std::atomic<bool>[]> g_enabled;

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return s.substr(a, b - a);
}

// UTF-8 que acepta NewStringUTF: lo que no sea UTF-8 valido se toma como Latin-1 y los caracteres fuera del plano
// basico se cambian por '?'
std::string safeText(const std::string& s) {
    bool valid = true;
    for (size_t i = 0; i < s.size() && valid;) {
        const unsigned char c = s[i];
        const int extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        valid = extra >= 0 && i + extra < s.size();
        for (int k = 1; valid && k <= extra; ++k) valid = ((unsigned char)s[i + k] & 0xC0) == 0x80;
        i += (size_t)(extra < 0 ? 1 : extra + 1);
    }
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        if (c < 0x80) { out += c >= 0x20 ? (char)c : ' '; ++i; continue; }
        if (!valid) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); ++i; continue; }
        const int length = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        if (length == 4) out += '?'; else out.append(s, i, length);
        i += length;
    }
    return out;
}

std::string cleanName(std::string s) {
    s = trim(s);
    while (!s.empty() && std::strchr("$*#+-=>\"[", s.front())) s = trim(s.substr(1));
    while (!s.empty() && std::strchr("\"]:=", s.back())) s = trim(s.substr(0, s.size() - 1));
    return safeText(s);
}

// Un codigo "XXXXXXXX YYYY" (admite ':', '+' o nada entre ambos) a partir de `at`; ???? = valor por elegir
bool readCode(const std::string& s, size_t& at, Code& code, bool& open) {
    size_t i = at;
    uint32_t address = 0;
    for (int k = 0; k < 8; ++k, ++i) {
        if (i >= s.size() || hexValue(s[i]) < 0) return false;
        address = (address << 4) | (uint32_t)hexValue(s[i]);
    }
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == ':' || s[i] == '+')) ++i;
    uint32_t value = 0;
    open = false;
    for (int k = 0; k < 4; ++k, ++i) {
        if (i >= s.size()) return false;
        if (s[i] == '?') { open = true; continue; }
        if (hexValue(s[i]) < 0) return false;
        value = (value << 4) | (uint32_t)hexValue(s[i]);
    }
    if (i < s.size() && (hexValue(s[i]) >= 0 || s[i] == '?')) return false;  // mas cifras: no es un codigo
    code = { address, (uint16_t)value };
    at = i;
    return true;
}

void addCode(Cheat& cheat, const Code& code, bool open) {
    const uint32_t type = code.address >> 24;
    if (open || (type != 0x80 && type != 0x81 && type != 0xD0 && type != 0xD1) || (code.address & 0x00FFFFFFu) >= 0x00800000u)
        cheat.usable = false;
    cheat.codes.push_back(code);
}

// Todos los codigos de una cadena separados por ',', '+' o espacios
void addCodeList(Cheat& cheat, const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        Code code;
        bool open = false;
        if (readCode(s, i, code, open)) addCode(cheat, code, open);
        else ++i;
    }
}

void finish(Cheat& cheat, std::vector<Cheat>& out) {
    bool writes = false;
    for (const Code& c : cheat.codes) writes = writes || (c.address >> 28) == 0x8;
    if (!writes) cheat.usable = false;
    if (!cheat.codes.empty() && out.size() < kMaxCheats) {
        if (cheat.name.empty()) cheat.name = "Truco " + std::to_string(out.size() + 1);
        out.push_back(cheat);
    }
    cheat = Cheat{};
}

// "[3CE60709-7DF8A2F7-C:45]" o "crc 3CE60709-7DF8A2F7-C:45": cambia de juego dentro del archivo
bool sectionMarker(const std::string& line, uint32_t& a, uint32_t& b) {
    size_t i;
    if (line.size() > 18 && line[0] == '[') i = 1;
    else if (line.rfind("crc ", 0) == 0) i = 4;
    else return false;
    uint32_t values[2] = {};
    for (int v = 0; v < 2; ++v) {
        for (int k = 0; k < 8; ++k, ++i) {
            if (i >= line.size() || hexValue(line[i]) < 0) return false;
            values[v] = (values[v] << 4) | (uint32_t)hexValue(line[i]);
        }
        if (v == 0 && (i >= line.size() || line[i++] != '-')) return false;
    }
    a = values[0]; b = values[1];
    return true;
}

}  // namespace

void parse(const std::string& input, uint32_t crc1, uint32_t crc2, std::vector<Cheat>& out) {
    std::string text = input;
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    bool active = true;
    Cheat cheat;
    std::string pending;  // ultima linea que puede ser el titulo del siguiente bloque
    std::map<int, std::pair<std::string, std::string>> retro;  // RetroArch: indice -> (descripcion, codigos)
    for (size_t from = 0; from <= text.size();) {
        size_t to = text.find('\n', from);
        if (to == std::string::npos) to = text.size();
        const std::string line = trim(text.substr(from, to - from));
        from = to + 1;
        uint32_t a = 0, b = 0;
        if (sectionMarker(line, a, b)) { finish(cheat, out); pending.clear(); active = a == crc1 && b == crc2; continue; }
        if (!active) continue;
        if (line.empty()) { finish(cheat, out); continue; }
        if (line.rfind("//", 0) == 0 || line[0] == ';') continue;
        if (line.rfind("cheat", 0) == 0) {  // RetroArch: cheatN_desc / cheatN_code
            int index = 0;
            char key[16] = {};
            if (std::sscanf(line.c_str(), "cheat%d_%15[a-z]", &index, key) == 2) {
                const size_t quote = line.find('"'), last = line.rfind('"');
                const std::string value = quote != std::string::npos && last > quote ? line.substr(quote + 1, last - quote - 1) : "";
                if (std::strcmp(key, "desc") == 0) retro[index].first = value;
                else if (std::strcmp(key, "code") == 0) retro[index].second = value;
                continue;
            }
            if (line.rfind("cheats", 0) == 0) continue;
        }
        if (line.size() > 5 && (line.rfind("Cheat", 0) == 0) && line[5] >= '0' && line[5] <= '9') {  // Project64
            const size_t equals = line.find('='), quote = line.find('"');
            if (equals != std::string::npos && quote != std::string::npos && quote == equals + 1) {
                const size_t last = line.find('"', quote + 1);
                if (last != std::string::npos && line.substr(0, equals).find('_') == std::string::npos) {
                    finish(cheat, out);
                    cheat.name = cleanName(line.substr(quote + 1, last - quote - 1));
                    addCodeList(cheat, line.substr(last + 1));
                    finish(cheat, out);
                }
            }
            continue;  // notas y opciones (CheatN_N, CheatN_O)
        }
        if (line.rfind("Name=", 0) == 0 || line.rfind("gn ", 0) == 0 || line.rfind("cd ", 0) == 0) continue;
        if (line.rfind("cn ", 0) == 0) { finish(cheat, out); cheat.name = cleanName(line.substr(3)); pending = cheat.name; continue; }
        size_t i = 0;
        Code code;
        bool open = false;
        if (readCode(line, i, code, open) && (i == line.size() || std::strchr(" \t,;/(#\"-+", line[i]))) {
            if (cheat.codes.empty() && cheat.name.empty()) cheat.name = pending;
            addCode(cheat, code, open);
            continue;
        }
        if (!cheat.codes.empty()) finish(cheat, out);
        pending = cleanName(line);
        cheat.name.clear();
    }
    finish(cheat, out);
    for (const auto& entry : retro) {
        Cheat r;
        r.name = cleanName(entry.second.first);
        addCodeList(r, entry.second.second);
        finish(r, out);
    }
}

void load(std::vector<Cheat> cheats) {
    g_cheats = std::move(cheats);
    g_enabled = std::make_unique<std::atomic<bool>[]>(g_cheats.size() + 1);
    for (size_t i = 0; i <= g_cheats.size(); ++i) g_enabled[i] = false;
}

int count() { return (int)g_cheats.size(); }
const Cheat& at(int index) { return g_cheats[(size_t)index]; }
bool enabled(int index) { return index >= 0 && index < count() && g_enabled[index].load(); }
void setEnabled(int index, bool on) {
    if (index >= 0 && index < count()) g_enabled[index].store(on && g_cheats[(size_t)index].usable);
}
int enabledCount() {
    int n = 0;
    for (int i = 0; i < count(); ++i) n += enabled(i);
    return n;
}

void apply(uint8_t* rdram) {
    for (int i = 0; i < count(); ++i) {
        if (!g_enabled[i].load(std::memory_order_relaxed)) continue;
        bool pass = true;  // se cumplen todas las condiciones anteriores a la proxima escritura
        for (const Code& c : g_cheats[(size_t)i].codes) {
            const uint32_t type = c.address >> 24, offset = c.address & 0x007FFFFFu;
            const bool half = (type & 1u) != 0;
            uint16_t* const word = reinterpret_cast<uint16_t*>(rdram + ((offset & ~1u) ^ 2u));
            uint8_t* const byte = rdram + (offset ^ 3u);
            if ((type >> 4) == 0xD) {
                pass = pass && (half ? *word == c.value : *byte == (uint8_t)c.value);
                continue;
            }
            if (pass) {
                if (half) *word = c.value;
                else *byte = (uint8_t)c.value;
            }
            pass = true;
        }
    }
}

}  // namespace gameshark
