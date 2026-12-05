#include "calimage.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>

namespace cal {

namespace {

struct Func {
    const char* name;
    int cls, first_rng, n, size;
    std::vector<const char*> labels;
};

// Record address = $0040 + BASE[class] + size * (RBASE[class] + min(RNG, 7))  (ROM w_8D85)
const int BASE[] = {0x00, 0x3C, 0x55, 0x8C, 0x9B, 0xF3};
const int RBASE[] = {2, 2, 4, 2, -1, -1};

std::vector<Item> build_items() {
    const std::vector<Func> funcs = {
        {"DCV", 0, -2, 5, 11, {"30mV", "300mV", "3V", "30V", "300V"}},
        {"ACV", 1, -2, 5, 5, {"30mV", "300mV", "3V", "30V", "300V"}},
        {"DCI", 2, -4, 5, 11, {"300uA", "3mA", "30mA", "300mA", "1A"}},
        {"ACI", 3, -2, 3, 5, {"30mA", "300mA", "1A"}},
        {"OHM", 4, 1, 7, 11, {"30", "300", "3k", "30k", "300k", "3M", "30M"}},
        {"OHMF", 5, 1, 7, 11, {"30", "300", "3k", "30k", "300k", "3M", "30M"}},
    };
    std::vector<Item> out;
    for (const auto& f : funcs)
        for (int k = 0; k < f.n; ++k) {
            int rng = std::min(f.first_rng + k, 7);
            int a = LO + BASE[f.cls] + f.size * (RBASE[f.cls] + rng);
            out.push_back({std::string(f.name) + " " + f.labels[k], a, f.size, Item::Record});
        }
    out.push_back({"AC shared", 0x0077, 5, Item::Record});
    out.push_back({"global K", 0x018B, 8, Item::Pair});
    out.push_back({"trim", 0x0193, 2, Item::Pair});
    std::sort(out.begin(), out.end(), [](const Item& a, const Item& b) { return a.addr < b.addr; });
    return out;
}

void put_be(std::vector<uint8_t>& v, size_t at, uint32_t x, int n) {
    for (int i = 0; i < n; ++i) v[at + i] = uint8_t(x >> (8 * (n - 1 - i)));
}

uint32_t get_be(const uint8_t* p, int n) {
    uint32_t x = 0;
    for (int i = 0; i < n; ++i) x = x << 8 | p[i];
    return x;
}

const char MAGIC[8] = {'3', '4', '5', '7', 'C', 'A', 'L', 0};

}  // namespace

const std::vector<Item>& items() {
    static const std::vector<Item> v = build_items();
    return v;
}

const Item& calnum_item() {
    static const Item it{"CALNUM", CALNUM, 2, Item::Raw};
    return it;
}

bool unreferenced(int a) {
    return (a >= 0x0128 && a <= 0x0132) || (a >= 0x0180 && a <= 0x018A) ||
           (a >= 0x0195 && a <= 0x01FC) || a == PROBE;
}

uint8_t record_checksum(const uint8_t* rec, int len) {
    unsigned s = 0;
    for (int i = 0; i < len - 1; ++i) s += rec[i];
    return uint8_t(~s & 0xFF);
}

bool item_ok(const Image& img, const Item& it) {
    const uint8_t* p = img.data() + it.addr;
    switch (it.kind) {
    case Item::Record:
        return record_checksum(p, it.len) == p[it.len - 1];
    case Item::Pair:
        for (int i = 0; i < it.len / 2; ++i)
            if (uint8_t(~p[i]) != p[i + it.len / 2]) return false;
        return true;
    default:
        return true;
    }
}

std::vector<std::string> validate(const Image& img) {
    std::vector<std::string> bad;
    char buf[96];
    for (const auto& it : items())
        if (!item_ok(img, it)) {
            std::snprintf(buf, sizeof buf, "%s @ $%04X: %s", it.name.c_str(), it.addr,
                          it.kind == Item::Pair ? "complement copy mismatch" : "checksum wrong");
            bad.push_back(buf);
        }
    return bad;
}

uint16_t calnum(const Image& img) { return uint16_t(img[CALNUM] << 8 | img[CALNUM + 1]); }

uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

FileResult parse_file(const std::vector<uint8_t>& b) {
    FileResult r;
    if (b.size() < size_t(SIZE)) {
        r.error = "file too short (" + std::to_string(b.size()) + " bytes; a cal backup has 448)";
        return r;
    }
    std::copy(b.begin(), b.begin() + SIZE, r.img.begin() + LO);
    if (b.size() == size_t(SIZE)) {          // WinGPIB: no trailer, no file checksum
        r.ok = true;
        return r;
    }
    const uint8_t* t = b.data() + SIZE;
    size_t rest = b.size() - SIZE;
    if (rest < 12 || !std::equal(MAGIC, MAGIC + 8, t)) {
        r.error = "not a 3457A cal backup (" + std::to_string(b.size()) +
                  " bytes, and no 3457CAL trailer after the first 448)";
        return r;
    }
    size_t len = get_be(t + 10, 2);
    if (len < size_t(TRAILER_LEN) || len != rest) {
        r.error = "trailer length " + std::to_string(len) + " doesn't match the file (" +
                  std::to_string(rest) + " bytes after the data)";
        return r;
    }
    if (crc32(t, len - 4) != get_be(t + len - 4, 4)) {
        r.error = "trailer checksum wrong: the file is damaged";
        return r;
    }
    if (crc32(b.data(), SIZE) != get_be(t + 12, 4)) {
        r.error = "data checksum wrong: the cal data in the file is damaged";
        return r;
    }
    r.tr.present = true;
    r.tr.version = t[8];
    r.tr.flags = t[9];
    r.tr.written.assign(reinterpret_cast<const char*>(t + 16), 20);
    const char* lab = reinterpret_cast<const char*>(t + 36);
    r.tr.label.assign(lab, strnlen(lab, 32));
    r.ok = true;
    return r;
}

FileResult load_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        FileResult r;
        r.error = "can't open " + path;
        return r;
    }
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return parse_file(b);
}

std::vector<uint8_t> make_file(const Image& img, int flags, const std::string& label,
                               const std::string& utc_iso) {
    std::vector<uint8_t> v(img.begin() + LO, img.begin() + LO + SIZE);
    v.resize(SIZE + TRAILER_LEN, 0);
    size_t t = SIZE;
    std::copy(MAGIC, MAGIC + 8, v.begin() + t);
    v[t + 8] = 1;
    v[t + 9] = uint8_t(flags);
    put_be(v, t + 10, TRAILER_LEN, 2);
    put_be(v, t + 12, crc32(v.data(), SIZE), 4);
    for (size_t i = 0; i < 20 && i < utc_iso.size(); ++i) v[t + 16 + i] = uint8_t(utc_iso[i]);
    for (size_t i = 0; i < 32 && i < label.size(); ++i) v[t + 36 + i] = uint8_t(label[i]);
    put_be(v, t + TRAILER_LEN - 4, crc32(v.data() + t, TRAILER_LEN - 4), 4);
    return v;
}

bool save_file(const std::string& path, const std::vector<uint8_t>& bytes, std::string& err) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        err = "can't write " + path;
        return false;
    }
    f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!f) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

std::string utc_now_iso() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

}  // namespace cal
