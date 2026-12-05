// Byte links to a Prologix GPIB adapter: TCP (GPIB-ETHERNET) or a serial port (GPIB-USB,
// which appears as a virtual COM port / tty on every OS).
#pragma once
#include <memory>
#include <string>

namespace cal {

class Link {
public:
    virtual ~Link() = default;
    virtual void write(const std::string& s) = 0;          // throws std::runtime_error
    // One line without its CR/LF; throws std::runtime_error on timeout or a closed link.
    virtual std::string read_line(double timeout_s) = 0;
    // Throw away whatever arrives within quiet_ms (and anything already buffered).
    virtual void discard_input(int quiet_ms) = 0;
    virtual std::string describe() const = 0;
};

std::unique_ptr<Link> open_tcp(const std::string& host, int port);   // throws
std::unique_ptr<Link> open_serial(const std::string& port);          // throws ("COM3", "/dev/ttyUSB0")

}  // namespace cal
