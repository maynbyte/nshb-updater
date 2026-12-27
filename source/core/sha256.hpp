#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace nshb::core {

class Sha256 {
public:
    Sha256();
    void update(const uint8_t* data, size_t len);
    void update(const std::string& data);
    std::array<uint8_t, 32> finalize();
    std::string finalize_hex();

    static std::string hash_bytes_hex(const uint8_t* data, size_t len);
    static std::string hash_string_hex(const std::string& data);
    static bool is_valid_hex_digest(const std::string& hex);
    static std::string normalize_hex_digest(const std::string& digest);

private:
    void transform(const uint8_t block[64]);

    uint32_t state_[8];
    uint64_t bit_count_ = 0;
    uint8_t buffer_[64];
    size_t buffer_len_ = 0;
    bool finalized_ = false;
    std::array<uint8_t, 32> digest_{};
};

} // namespace nshb::core
