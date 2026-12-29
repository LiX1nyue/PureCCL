#include "AlgorithmUtils.h"

#include <array>
#include <cerrno>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <random>
#include <sstream>
#include <system_error>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

class Sha256 {
public:
    Sha256()
        : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19},
          bit_length_(0),
          buffer_length_(0)
    {
    }

    void Update(const uint8_t* data, size_t length)
    {
        for (size_t i = 0; i < length; ++i) {
            buffer_[buffer_length_++] = data[i];
            if (buffer_length_ == 64) {
                Transform(buffer_);
                bit_length_ += 512;
                buffer_length_ = 0;
            }
        }
    }

    std::string FinalHex()
    {
        bit_length_ += static_cast<uint64_t>(buffer_length_) * 8;
        buffer_[buffer_length_++] = 0x80;
        if (buffer_length_ > 56) {
            while (buffer_length_ < 64) {
                buffer_[buffer_length_++] = 0;
            }
            Transform(buffer_);
            buffer_length_ = 0;
        }
        while (buffer_length_ < 56) {
            buffer_[buffer_length_++] = 0;
        }
        for (int i = 7; i >= 0; --i) {
            buffer_[buffer_length_++] = static_cast<uint8_t>((bit_length_ >> (i * 8)) & 0xff);
        }
        Transform(buffer_);

        std::ostringstream out;
        out << std::hex << std::setfill('0');
        for (uint32_t value : state_) {
            out << std::setw(8) << value;
        }
        return out.str();
    }

private:
    static uint32_t RotateRight(uint32_t value, uint32_t bits)
    {
        return (value >> bits) | (value << (32 - bits));
    }

    void Transform(const uint8_t block[64])
    {
        static constexpr uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
        };

        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = RotateRight(w[i - 15], 7) ^ RotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = RotateRight(w[i - 2], 17) ^ RotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];
        uint32_t e = state_[4];
        uint32_t f = state_[5];
        uint32_t g = state_[6];
        uint32_t h = state_[7];

        for (int i = 0; i < 64; ++i) {
            const uint32_t s1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + s1 + ch + k[i] + w[i];
            const uint32_t s0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = s0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<uint32_t, 8> state_;
    uint64_t bit_length_;
    uint8_t buffer_[64];
    size_t buffer_length_;
};

} // namespace

namespace algorithm_utils {

int ParseVersionNumber(const std::string& name)
{
    if (name.size() < 2 || name[0] != 'v') {
        return 0;
    }
    int value = 0;
    for (size_t i = 1; i < name.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(name[i]))) {
            return 0;
        }
        const int digit = name[i] - '0';
        if (value > (std::numeric_limits<int>::max() - digit) / 10) {
            return 0;
        }
        value = value * 10 + digit;
    }
    return value;
}

std::string JsonEscape(const std::string& value)
{
    std::string result;
    result.reserve(value.size());
    for (char ch : value) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\b': result += "\\b"; break;
            case '\f': result += "\\f"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (uch < 0x20) {
                    std::ostringstream escaped;
                    escaped << "\\u" << std::hex << std::setw(4)
                            << std::setfill('0') << static_cast<int>(uch);
                    result += escaped.str();
                } else {
                    result.push_back(ch);
                }
                break;
        }
    }
    return result;
}

std::string CurrentUtcTimestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm utc_time{};
    gmtime_r(&now, &utc_time);
    std::ostringstream out;
    out << std::put_time(&utc_time, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

std::string GenerateUid()
{
    thread_local std::random_device generator;
    static const char kHexDigits[] = "0123456789abcdef";

    std::string uid;
    uid.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            uid.push_back('-');
        }
        uint8_t byte = static_cast<uint8_t>(generator() & 0xff);
        if (i == 6) {
            byte = static_cast<uint8_t>((byte & 0x0f) | 0x40);  // UUID version 4
        } else if (i == 8) {
            byte = static_cast<uint8_t>((byte & 0x3f) | 0x80);  // UUID variant
        }
        uid.push_back(kHexDigits[byte >> 4]);
        uid.push_back(kHexDigits[byte & 0x0f]);
    }
    return uid;
}

bool ComputeFileSha256(const std::filesystem::path& file_path, std::string& digest)
{
    std::ifstream in(file_path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }

    Sha256 sha;
    char buffer[4096];
    while (in) {
        in.read(buffer, sizeof(buffer));
        const std::streamsize count = in.gcount();
        if (count > 0) {
            sha.Update(reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(count));
        }
    }
    digest = sha.FinalHex();
    return true;
}

std::filesystem::path AbsolutePath(const std::filesystem::path& path)
{
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    return ec ? path : absolute.lexically_normal();
}

bool RunCommand(const std::vector<std::string>& args,
                       const std::filesystem::path& log_path)
{
    {
        std::ofstream log(log_path, std::ios::out | std::ios::app);
        log << "$";
        for (const std::string& arg : args) {
            log << ' ' << arg;
        }
        log << '\n';
    }

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& arg : args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    // Launch safely when other upload/run threads are active in this process.
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        return false;
    }
    pid_t pid = 0;
    int rc = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log_path.c_str(),
                                             O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (rc == 0) {
        rc = posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
    }
    if (rc == 0) {
        rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    }
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        std::ofstream log(log_path, std::ios::out | std::ios::app);
        log << "failed to launch command: " << std::system_category().message(rc) << '\n';
        return false;
    }

    int status = 0;
    pid_t waited;
    do {
        waited = ::waitpid(pid, &status, 0);
    } while (waited == -1 && errno == EINTR);
    if (waited != pid) {
        std::ofstream log(log_path, std::ios::out | std::ios::app);
        log << "failed to wait for command\n";
        return false;
    }
    if (WIFEXITED(status)) {
        const int exit_code = WEXITSTATUS(status);
        if (exit_code != 0) {
            std::ofstream log(log_path, std::ios::out | std::ios::app);
            log << "command exited with code " << exit_code << '\n';
            return false;
        }
        return true;
    }
    if (WIFSIGNALED(status)) {
        std::ofstream log(log_path, std::ios::out | std::ios::app);
        log << "command terminated by signal " << WTERMSIG(status) << '\n';
        return false;
    }
    std::ofstream log(log_path, std::ios::out | std::ios::app);
    log << "command terminated abnormally\n";
    return false;
}

std::string ReadTextFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return {};
    }
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

} // namespace algorithm_utils
