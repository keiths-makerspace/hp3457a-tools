// Unit tests for the item map, checks, CRC and backup file format (no meter needed).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "calimage.hpp"
#include "meter.hpp"

using namespace cal;

static int fails = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);            \
            ++fails;                                                     \
        }                                                                \
    } while (0)

static const Item& item(const std::string& n) {
    for (auto& it : items())
        if (it.name == n) return it;
    static Item none{"", 0, 0, Item::Raw};
    return none;
}

// a synthetic image where every item checks
static Image valid_image() {
    Image img{};
    for (int a = LO; a <= HI; ++a) img[a] = uint8_t(a * 7 + 3);
    for (auto& it : items()) {
        uint8_t* p = img.data() + it.addr;
        if (it.kind == Item::Record) p[it.len - 1] = record_checksum(p, it.len);
        if (it.kind == Item::Pair)
            for (int i = 0; i < it.len / 2; ++i) p[i + it.len / 2] = uint8_t(~p[i]);
    }
    return img;
}

int main() {
    // map: as hp3457a-re docs/CALIBRATION.md and the diag ROM's caltab
    CHECK(items().size() == 35);
    CHECK(item("DCV 30mV").addr == 0x0040);
    CHECK(item("DCV 3V").addr == 0x0056);
    CHECK(item("ACV 30mV").addr == 0x007C && item("ACV 30mV").len == 5);
    CHECK(item("DCI 300uA").addr == 0x0095);
    CHECK(item("ACI 1A").addr == 0x00D6);
    CHECK(item("OHM 30").addr == 0x00DB);
    CHECK(item("OHM 30M").addr == 0x011D);
    CHECK(item("OHMF 30").addr == 0x0133);
    CHECK(item("OHMF 30M").addr == 0x0175);
    CHECK(item("AC shared").addr == 0x0077);
    CHECK(item("global K").addr == 0x018B && item("global K").len == 8);
    CHECK(item("trim").addr == 0x0193 && item("trim").len == 2);
    int bytes = 0;
    for (auto& it : items()) bytes += it.len;
    CHECK(bytes == 24 * 11 + 9 * 5 + 8 + 2);   // 24 DC records, 9 AC-size, the two pairs
    CHECK(unreferenced(0x01FD) && unreferenced(0x0128) && !unreferenced(0x0127));

    // CRC-32 check value
    const char* nine = "123456789";
    CHECK(crc32(reinterpret_cast<const uint8_t*>(nine), 9) == 0xCBF43926u);

    // checks
    Image img = valid_image();
    CHECK(validate(img).empty());
    Image bad = img;
    bad[0x0056] ^= 1;
    CHECK(validate(bad).size() == 1);
    bad = img;
    bad[0x0194] ^= 1;
    CHECK(validate(bad).size() == 1);

    // file: trailer round trip
    auto f = make_file(img, VIA_DIAG, "SN 2826A12345", "2026-12-05T12:34:56Z");
    CHECK(f.size() == size_t(SIZE + TRAILER_LEN));
    auto r = parse_file(f);
    CHECK(r.ok && r.tr.present && r.tr.flags == VIA_DIAG);
    CHECK(r.tr.label == "SN 2826A12345" && r.tr.written == "2026-12-05T12:34:56Z");
    CHECK(std::equal(r.img.begin() + LO, r.img.end(), img.begin() + LO));
    // WinGPIB file: no trailer, accepted
    std::vector<uint8_t> w(img.begin() + LO, img.end());
    r = parse_file(w);
    CHECK(r.ok && !r.tr.present);
    // damage: data, trailer, length, foreign sizes
    auto d = f;
    d[100] ^= 1;
    CHECK(!parse_file(d).ok);
    d = f;
    d[SIZE + 40] ^= 1;
    CHECK(!parse_file(d).ok);
    d = f;
    d.pop_back();
    CHECK(!parse_file(d).ok);
    CHECK(!parse_file(std::vector<uint8_t>(512)).ok);
    CHECK(!parse_file(std::vector<uint8_t>(2048)).ok);
    CHECK(!parse_file(std::vector<uint8_t>(100)).ok);

    // HP's PEEK format
    CHECK(parse_peek(" 13.344000E+03") == 13344);
    CHECK(parse_peek("-23.219000E+03") == 0xA54D);
    CHECK(parse_peek(" 0.0000000E+00") == 0);

    // restore plan: one record differs -> it, then CALNUM + 1; probe/unreferenced untouched
    Image cur = img;
    Image want = img;
    want[0x0056] ^= 1;
    want[0x0056 + 10] = record_checksum(&want[0x0056], 11);
    want[0x01FD] = 0x77;                    // the file's probe byte must not matter
    auto p = plan_restore(cur, want, false);
    CHECK(p.differing.size() == 1 && p.differing[0].addr == 0x0056);
    CHECK(p.writes.size() == 2 && p.writes[1].addr == CALNUM);
    CHECK(calnum(p.want) == uint16_t(calnum(want) + 1));
    CHECK(p.want[0x01FD] == cur[0x01FD]);
    p = plan_restore(cur, cur, false);
    CHECK(p.writes.empty() && calnum(p.want) == calnum(cur));
    p = plan_restore(cur, want, true);
    CHECK(p.writes.size() == 1);            // CALNUM kept and already equal

    std::printf(fails ? "%d FAILED\n" : "all core tests passed\n", fails);
    return fails ? 1 : 0;
}
