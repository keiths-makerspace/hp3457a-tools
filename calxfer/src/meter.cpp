#include "meter.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>

namespace cal {

namespace {

std::string hex(const uint8_t* p, int n) {
    static const char* d = "0123456789ABCDEF";
    std::string s;
    for (int i = 0; i < n; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::string addr4(int a) {
    char b[8];
    std::snprintf(b, sizeof b, "$%04X", a);
    return b;
}

}  // namespace

Meter::Meter(std::unique_ptr<Link> link, int gpib_addr) : link_(std::move(link)) {
    // Set every adapter setting this program relies on: the adapter keeps them from the
    // last program that used it (WinGPIB turns on ++eot_enable 1 / ++eot_char 10, which adds
    // an extra LF to every reply ending in EOI). Controller mode, no auto-read, EOI with the
    // last byte, CR LF after commands, no EOT character, then the meter's address.
    for (const char* c : {"++mode 1", "++auto 0", "++eoi 1", "++eos 0", "++eot_enable 0",
                          "++read_tmo_ms 500"})
        send(c);
    send("++addr " + std::to_string(gpib_addr));
    link_->discard_input(200);           // anything a previous program left unread
}

void Meter::send(const std::string& cmd) { link_->write(cmd + "\n"); }

std::string Meter::query(const std::string& cmd, double wait_s) {
    send(cmd);
    auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        send("++spoll");
        std::string line;
        do line = link_->read_line(3.0);    // (an empty line is a stray terminator: skip it)
        while (line.find_first_not_of(" \t") == std::string::npos);
        int st = std::atoi(line.c_str());
        if (st & 0x10) break;
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (el > wait_s)
            throw std::runtime_error(cmd + ": no reply (status byte " + std::to_string(st) + ")");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    send("++read 10");                   // until LF: HP's firmware sends no EOI there
    return link_->read_line(5.0);
}

std::string Meter::ident() {
    std::string id = query("ID?", 5.0);
    if (id.rfind("HP3457A DIAG", 0) == 0)
        rom_ = Rom::Diag;
    else if (id.rfind("HP3457A", 0) == 0)
        rom_ = Rom::HpFirmware;
    else
        rom_ = Rom::Unknown;
    return id;
}

int parse_peek(const std::string& reply) {
    char* end = nullptr;
    double v = std::strtod(reply.c_str(), &end);
    if (end == reply.c_str()) throw std::runtime_error("PEEK reply not a number: " + reply);
    return int(std::lround(v)) & 0xFFFF;
}

Image Meter::read_cal(const Progress& progress) {
    Image img{};
    if (rom_ == Rom::Diag) {
        std::string r = query("CALDUMP?", 10.0);
        size_t comma = r.find(',');
        if (comma != size_t(2 * SIZE) || r.size() < comma + 9)
            throw std::runtime_error("CALDUMP? reply has the wrong length");
        for (int i = 0; i < SIZE; ++i) {
            int h = hexval(r[2 * i]), l = hexval(r[2 * i + 1]);
            if (h < 0 || l < 0) throw std::runtime_error("CALDUMP? reply damaged (not hex)");
            img[LO + i] = uint8_t(h << 4 | l);
        }
        uint32_t crc = uint32_t(std::strtoul(r.substr(comma + 1, 8).c_str(), nullptr, 16));
        if (crc != crc32(img.data() + LO, SIZE))
            throw std::runtime_error("CALDUMP? reply damaged (CRC mismatch)");
        if (progress) progress(1, 1);
        return img;
    }
    if (rom_ != Rom::HpFirmware) throw std::runtime_error("not a 3457A (ID? first)");
    for (int a = LO; a <= HI; a += 2) {               // as WinGPIB: 224 PEEKs
        int v = parse_peek(query("PEEK " + std::to_string(a), 5.0));
        img[a] = uint8_t(v >> 8);
        img[a + 1] = uint8_t(v);
        if (progress) progress((a - LO) / 2 + 1, SIZE / 2);
    }
    return img;
}

Plan plan_restore(const Image& cur, const Image& img, bool keep_calnum) {
    Plan p;
    p.want = img;
    for (int a = LO; a <= HI; ++a)
        if (unreferenced(a)) p.want[a] = cur[a];         // never written
    for (const auto& it : items())
        if (!std::equal(img.begin() + it.addr, img.begin() + it.addr + it.len,
                        cur.begin() + it.addr))
            p.differing.push_back(it);
    if (p.differing.empty()) {                           // nothing to do: CALNUM untouched
        p.want[CALNUM] = cur[CALNUM];
        p.want[CALNUM + 1] = cur[CALNUM + 1];
        return p;
    }
    uint16_t n = calnum(img);
    if (!keep_calnum) n = uint16_t(n + 1);
    p.want[CALNUM] = uint8_t(n >> 8);
    p.want[CALNUM + 1] = uint8_t(n);
    p.writes = p.differing;
    if (p.want[CALNUM] != cur[CALNUM] || p.want[CALNUM + 1] != cur[CALNUM + 1])
        p.writes.push_back(calnum_item());
    return p;
}

Image Meter::restore(const Image& img, const RestoreOptions& opt, const Log& log) {
    if (rom_ != Rom::Diag)
        throw std::runtime_error("writing needs the diagnostic ROM in HP-IB mode");
    auto problems = validate(img);
    if (!problems.empty()) {
        std::string m = "the image is refused (HP's firmware would reject it):";
        for (auto& s : problems) m += "\n  " + s;
        throw std::runtime_error(m);
    }
    Image cur = read_cal();
    Plan p = plan_restore(cur, img, opt.keep_calnum);
    if (p.differing.empty()) {
        log("The meter already holds these cal records: nothing written.");
        return p.want;
    }
    std::string names;
    for (auto& it : p.differing) names += (names.empty() ? "" : ", ") + it.name;
    log(std::to_string(p.differing.size()) + " item(s) differ: " + names);
    log("Press ENT on the meter to allow the write (any other key refuses) ...");
    if (query("CALEN " + std::to_string(p.writes.size()), 40.0) != "1")
        throw std::runtime_error("refused on the meter (or no key within 30 s): nothing written");
    try {
        for (const auto& it : p.writes) {
            std::string r = query("CALREC " + std::to_string(it.addr) + "," +
                                      hex(p.want.data() + it.addr, it.len),
                                  8.0);
            log("  " + it.name + "  " + addr4(it.addr) + "  " + (r == "0" ? "ok" : "ERROR " + r));
            if (r != "0")
                throw std::runtime_error("writing " + it.name + " (" + addr4(it.addr) +
                                         ") failed: " + r);
        }
    } catch (...) {
        try { query("CALDIS", 5.0); } catch (...) {}
        throw;
    }
    query("CALDIS", 5.0);
    Image got = read_cal();
    std::string bad;
    for (int a = LO; a <= HI; ++a)
        if (got[a] != p.want[a]) bad += " " + addr4(a);
    if (!bad.empty()) throw std::runtime_error("read back differs at" + bad);
    log("Read back: the meter holds exactly what was written.");
    return p.want;
}

}  // namespace cal
