// The meter behind a Prologix adapter: the diagnostic ROM's HP-IB mode (backup and restore)
// or HP's own firmware (backup only, with PEEK like WinGPIB). docs/CAL_TRANSFER.md,
// hp3457a-re docs/DIAG_ROM.md "HP-IB mode" and "Cal writes".
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "calimage.hpp"
#include "link.hpp"

namespace cal {

using Log = std::function<void(const std::string&)>;
using Progress = std::function<void(int done, int total)>;

class Meter {
public:
    enum class Rom { Unknown, Diag, HpFirmware };

    Meter(std::unique_ptr<Link> link, int gpib_addr);   // sets the adapter up (++mode 1 ...)

    // Send a command, serial-poll until MAV ($10) - as WinGPIB does - then read one line.
    std::string query(const std::string& cmd, double wait_s = 10.0);
    void send(const std::string& cmd);

    std::string ident();                 // ID? -> sets rom()
    Rom rom() const { return rom_; }
    std::string describe() const { return link_->describe(); }

    // $0040-$01FF. Diagnostic ROM: CALDUMP? (CRC-checked). HP firmware: 224 PEEKs.
    Image read_cal(const Progress& progress = nullptr);

    struct RestoreOptions {
        bool keep_calnum = false;        // default: CALNUM = the image's + 1 (the change shows)
    };
    // Write the items of img that differ from the meter (diagnostic ROM only; ENT on the
    // meter allows it). Returns the image now expected in the meter (verified by read-back).
    // Throws on refusal, an item error, or a read-back mismatch.
    Image restore(const Image& img, const RestoreOptions& opt, const Log& log);

private:
    std::unique_ptr<Link> link_;
    Rom rom_ = Rom::Unknown;
};

// The image a restore of img would leave in a meter now holding cur (CALNUM per opt; the
// probe and unreferenced bytes are not written), and the items it would write.
struct Plan {
    Image want{};
    std::vector<Item> writes;            // in address order, CALNUM last
    std::vector<Item> differing;         // items (not CALNUM) that differ
};
Plan plan_restore(const Image& cur, const Image& img, bool keep_calnum);

// HP's PEEK reply (" 13.344000E+03") -> the 16-bit cell.
int parse_peek(const std::string& reply);

}  // namespace cal
