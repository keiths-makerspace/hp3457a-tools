#include "link.hpp"

#include <chrono>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace cal {

namespace {

using Clock = std::chrono::steady_clock;

// Line assembly shared by both links: bytes come in from fill(timeout_ms).
class LineLink : public Link {
public:
    std::string read_line(double timeout_s) override {
        auto end = Clock::now() + std::chrono::milliseconds(long(timeout_s * 1000));
        for (;;) {
            size_t nl = buf_.find('\n');
            if (nl != std::string::npos) {
                std::string line = buf_.substr(0, nl);
                buf_.erase(0, nl + 1);
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                return line;
            }
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now());
            if (left.count() <= 0) throw std::runtime_error("no reply from the adapter (timeout)");
            fill(int(left.count() > 200 ? 200 : left.count()));
        }
    }

    void discard_input(int quiet_ms) override {
        for (;;) {
            size_t before = buf_.size();
            fill(quiet_ms);
            if (buf_.size() == before) break;   // quiet for quiet_ms
        }
        buf_.clear();
    }

protected:
    virtual void fill(int timeout_ms) = 0;   // append whatever arrives within timeout_ms
    std::string buf_;
};

#ifdef _WIN32
struct WsaInit {
    WsaInit() {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
    }
};
using sock_t = SOCKET;
const sock_t BAD_SOCK = INVALID_SOCKET;
void close_sock(sock_t s) { closesocket(s); }
#else
using sock_t = int;
const sock_t BAD_SOCK = -1;
void close_sock(sock_t s) { ::close(s); }
#endif

class TcpLink : public LineLink {
public:
    TcpLink(const std::string& host, int port) : what_(host + ":" + std::to_string(port)) {
#ifdef _WIN32
        static WsaInit wsa;
#endif
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res)
            throw std::runtime_error("can't resolve " + host);
        for (addrinfo* a = res; a; a = a->ai_next) {
            s_ = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s_ == BAD_SOCK) continue;
            if (connect(s_, a->ai_addr, int(a->ai_addrlen)) == 0) break;
            close_sock(s_);
            s_ = BAD_SOCK;
        }
        freeaddrinfo(res);
        if (s_ == BAD_SOCK) throw std::runtime_error("can't connect to " + what_);
        int one = 1;
        setsockopt(s_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    }
    ~TcpLink() override {
        if (s_ != BAD_SOCK) close_sock(s_);
    }
    void write(const std::string& s) override {
        size_t done = 0;
        while (done < s.size()) {
            int n = send(s_, s.data() + done, int(s.size() - done), 0);
            if (n <= 0) throw std::runtime_error("connection to " + what_ + " lost");
            done += size_t(n);
        }
    }
    std::string describe() const override { return "TCP " + what_; }

protected:
    void fill(int timeout_ms) override {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s_, &rd);
        timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        int r = select(int(s_) + 1, &rd, nullptr, nullptr, &tv);
        if (r <= 0) return;
        char tmp[4096];
        int n = recv(s_, tmp, sizeof tmp, 0);
        if (n <= 0) throw std::runtime_error("connection to " + what_ + " closed");
        buf_.append(tmp, size_t(n));
    }

private:
    sock_t s_ = BAD_SOCK;
    std::string what_;
};

#ifdef _WIN32
class SerialLink : public LineLink {
public:
    explicit SerialLink(const std::string& port) : what_(port) {
        std::string dev = port.rfind("\\\\.\\", 0) == 0 ? port : "\\\\.\\" + port;
        h_ = CreateFileA(dev.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                         nullptr);
        if (h_ == INVALID_HANDLE_VALUE) throw std::runtime_error("can't open " + port);
        DCB dcb{};
        dcb.DCBlength = sizeof dcb;
        GetCommState(h_, &dcb);
        dcb.BaudRate = 115200;   // the Prologix USB adapter ignores it (USB), but set it anyway
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = dcb.fOutX = dcb.fInX = FALSE;
        if (!SetCommState(h_, &dcb)) throw std::runtime_error("can't set up " + port);
        COMMTIMEOUTS to{};
        to.ReadIntervalTimeout = MAXDWORD;          // return what's there ...
        to.ReadTotalTimeoutMultiplier = MAXDWORD;
        to.ReadTotalTimeoutConstant = 50;           // ... or wait up to 50 ms for the first byte
        to.WriteTotalTimeoutConstant = 2000;
        SetCommTimeouts(h_, &to);
    }
    ~SerialLink() override { CloseHandle(h_); }
    void write(const std::string& s) override {
        DWORD n = 0;
        if (!WriteFile(h_, s.data(), DWORD(s.size()), &n, nullptr) || n != s.size())
            throw std::runtime_error("write to " + what_ + " failed");
    }
    std::string describe() const override { return "serial " + what_; }

protected:
    void fill(int timeout_ms) override {
        auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
        do {
            char tmp[512];
            DWORD n = 0;
            if (!ReadFile(h_, tmp, sizeof tmp, &n, nullptr))
                throw std::runtime_error("read from " + what_ + " failed");
            if (n) {
                buf_.append(tmp, n);
                return;
            }
        } while (Clock::now() < end);
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    std::string what_;
};
#else
class SerialLink : public LineLink {
public:
    explicit SerialLink(const std::string& port) : what_(port) {
        fd_ = ::open(port.c_str(), O_RDWR | O_NOCTTY);
        if (fd_ < 0) throw std::runtime_error("can't open " + port + ": " + std::strerror(errno));
        termios t{};
        tcgetattr(fd_, &t);
        cfmakeraw(&t);
        cfsetispeed(&t, B115200);
        cfsetospeed(&t, B115200);
        t.c_cflag |= CLOCAL | CREAD;
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        if (tcsetattr(fd_, TCSANOW, &t) != 0) throw std::runtime_error("can't set up " + port);
    }
    ~SerialLink() override { ::close(fd_); }
    void write(const std::string& s) override {
        size_t done = 0;
        while (done < s.size()) {
            ssize_t n = ::write(fd_, s.data() + done, s.size() - done);
            if (n <= 0) throw std::runtime_error("write to " + what_ + " failed");
            done += size_t(n);
        }
    }
    std::string describe() const override { return "serial " + what_; }

protected:
    void fill(int timeout_ms) override {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(fd_, &rd);
        timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        if (select(fd_ + 1, &rd, nullptr, nullptr, &tv) <= 0) return;
        char tmp[512];
        ssize_t n = ::read(fd_, tmp, sizeof tmp);
        if (n < 0) throw std::runtime_error("read from " + what_ + " failed");
        buf_.append(tmp, size_t(n));
    }

private:
    int fd_ = -1;
    std::string what_;
};
#endif

}  // namespace

std::unique_ptr<Link> open_tcp(const std::string& host, int port) {
    return std::make_unique<TcpLink>(host, port);
}

std::unique_ptr<Link> open_serial(const std::string& port) {
    return std::make_unique<SerialLink>(port);
}

}  // namespace cal
