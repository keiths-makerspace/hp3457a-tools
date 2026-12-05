// HP 3457A calibration RAM ($0040-$01FF): item map, checks, and the backup file format.
// Port of hp3457a-re tools/calimage.py; file format: docs/CAL_TRANSFER.md section 5.1.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cal {

constexpr int LO = 0x0040;          // first byte of the protected block
constexpr int HI = 0x01FF;          // last byte
constexpr int SIZE = HI + 1 - LO;   // 448 bytes: what WinGPIB saves
constexpr int PROBE = 0x01FD;       // the HP ROM's lock probe byte (never written)
constexpr int CALNUM = 0x01FE;      // 16-bit cal counter

// The image addressed like the meter: index = address, bytes below $0040 unused (0).
using Image = std::array<uint8_t, 0x200>;

struct Item {
    enum Kind { Record, Pair, Raw };
    std::string name;
    int addr;
    int len;        // bytes written as one unit (a record includes its checksum byte)
    Kind kind;
};

// Every item a restore writes: 33 records (incl. the shared AC record) and the two
// complement pairs, in address order. CALNUM is separate (calnum_item()).
const std::vector<Item>& items();
const Item& calnum_item();

// Bytes the firmware doesn't reference (not written by a restore) and the probe byte.
bool unreferenced(int addr);

uint8_t record_checksum(const uint8_t* rec, int len);   // ~(sum of the first len-1) & $FF
bool item_ok(const Image& img, const Item& it);
std::vector<std::string> validate(const Image& img);    // problems; empty = HP would accept it
uint16_t calnum(const Image& img);

uint32_t crc32(const uint8_t* p, size_t n);             // IEEE 802.3, as zlib

// ---- backup file: 448 bytes (WinGPIB) + optional trailer -------------------------------
constexpr int TRAILER_LEN = 72;
enum Flags : uint8_t { VIA_DIAG = 1, VIA_HP_FIRMWARE = 2 };

struct Trailer {
    bool present = false;   // false: a WinGPIB file, no file checksum
    int version = 0;
    int flags = 0;
    std::string written;    // UTC, "yyyy-mm-ddThh:mm:ssZ"
    std::string label;      // free text (meter label/serial), up to 32 characters
};

struct FileResult {
    bool ok = false;
    std::string error;      // why it was refused
    Image img{};
    Trailer tr;
};

FileResult parse_file(const std::vector<uint8_t>& bytes);
FileResult load_file(const std::string& path);
std::vector<uint8_t> make_file(const Image& img, int flags, const std::string& label,
                               const std::string& utc_iso);
bool save_file(const std::string& path, const std::vector<uint8_t>& bytes, std::string& err);
std::string utc_now_iso();

}  // namespace cal
