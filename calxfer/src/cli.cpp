// calxfer-cli: the same operations as the GUI, from a terminal (and for scripted tests).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

#include "calimage.hpp"
#include "meter.hpp"

using namespace cal;

static const char* USAGE =
    "calxfer-cli - HP 3457A cal RAM backup/restore through a Prologix adapter\n"
    "\n"
    "  calxfer-cli check   FILE                      check a backup file (no meter needed)\n"
    "  calxfer-cli backup  FILE  [link] [--label T]  read the meter, save FILE with a trailer\n"
    "  calxfer-cli restore FILE  [link] [--keep-calnum]\n"
    "                                                write what differs (ENT on the meter)\n"
    "  calxfer-cli cycle         [link]              backup, write a changed copy, verify,\n"
    "                                                write the original back, verify identical\n"
    "  link: --host 127.0.0.1 --port 1234 (Prologix Ethernet) or --serial COM3 (USB),\n"
    "        --addr 22 (the meter's GPIB address)\n"
    "\n"
    "Restore writes the meter's protected cal RAM: a PROPOSAL, for the emulator until\n"
    "reviewed for a real meter (hp3457a-re docs/CAL_TRANSFER.md).\n";

static void print_check(const FileResult& f) {
    if (!f.ok) {
        std::printf("REFUSED: %s\n", f.error.c_str());
        return;
    }
    if (f.tr.present)
        std::printf("file checksum OK; written %s%s%s\n", f.tr.written.c_str(),
                    f.tr.label.empty() ? "" : ", label: ", f.tr.label.c_str());
    else
        std::printf("no file checksum (WinGPIB format)\n");
    auto bad = validate(f.img);
    for (auto& s : bad) std::printf("  BAD %s\n", s.c_str());
    std::printf("%zu of %zu items valid, CALNUM %u: %s\n", items().size() - bad.size(),
                items().size(), calnum(f.img), bad.empty() ? "OK to write" : "NOT writable");
}

static Image changed_copy(const Image& img) {
    Image b = img;
    const Item* it = nullptr;
    for (auto& x : items())
        if (x.name == "DCV 3V") it = &x;
    int a = it->addr;
    uint32_t v = uint32_t(b[a + 6] << 16 | b[a + 7] << 8 | b[a + 8]) + 1;
    b[a + 6] = uint8_t(v >> 16);
    b[a + 7] = uint8_t(v >> 8);
    b[a + 8] = uint8_t(v);
    b[a + 10] = record_checksum(&b[a], 11);
    return b;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fputs(USAGE, stdout);
        return 1;
    }
    std::string cmd = argv[1], file, host = "127.0.0.1", serial, label;
    int port = 1234, addr = 22;
    bool keep = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error("missing value after " + a);
            return argv[++i];
        };
        try {
            if (a == "--host") host = next();
            else if (a == "--port") port = std::stoi(next());
            else if (a == "--serial") serial = next();
            else if (a == "--addr") addr = std::stoi(next());
            else if (a == "--label") label = next();
            else if (a == "--keep-calnum") keep = true;
            else if (file.empty() && a[0] != '-') file = a;
            else throw std::runtime_error("unknown argument " + a);
        } catch (std::exception& e) {
            std::fprintf(stderr, "%s\n", e.what());
            return 1;
        }
    }
    try {
        if (cmd == "check") {
            auto f = load_file(file);
            print_check(f);
            return f.ok && validate(f.img).empty() ? 0 : 2;
        }
        auto link = serial.empty() ? open_tcp(host, port) : open_serial(serial);
        Meter m(std::move(link), addr);
        std::string id = m.ident();
        std::printf("meter: %s (%s, GPIB %d)\n", id.c_str(), m.describe().c_str(), addr);
        auto log = [](const std::string& s) { std::printf("%s\n", s.c_str()); std::fflush(stdout); };
        if (cmd == "backup") {
            Image img = m.read_cal([](int d, int n) {
                if (n > 1 && d % 32 == 0) std::printf("  %d/%d\n", d, n);
            });
            int flags = m.rom() == Meter::Rom::Diag ? VIA_DIAG : VIA_HP_FIRMWARE;
            std::string err;
            if (!save_file(file, make_file(img, flags, label, utc_now_iso()), err))
                throw std::runtime_error(err);
            std::printf("saved %s (448 bytes + trailer)\n", file.c_str());
            print_check(load_file(file));                // what was written, read back
        } else if (cmd == "restore") {
            auto f = load_file(file);
            print_check(f);
            if (!f.ok) return 2;
            m.restore(f.img, {keep}, log);
        } else if (cmd == "cycle") {
            Image orig = m.read_cal();
            std::printf("1. backup taken; CALNUM %u\n", calnum(orig));
            std::printf("2. writing a copy with DCV 3V changed\n");
            m.restore(changed_copy(orig), {true}, log);
            std::printf("3. writing the original back\n");
            m.restore(orig, {true}, log);
            Image fin = m.read_cal();
            bool same = std::equal(fin.begin() + LO, fin.end(), orig.begin() + LO);
            std::printf("4. final read: %s\n", same ? "IDENTICAL to the first backup (all 448 bytes)"
                                                    : "DIFFERS from the first backup");
            return same ? 0 : 3;
        } else {
            std::fputs(USAGE, stdout);
            return 1;
        }
    } catch (std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
