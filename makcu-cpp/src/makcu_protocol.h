#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace makcu {
namespace detail {

struct MakApiFrame {
    uint8_t command;
    std::vector<uint8_t> payload;
};

using IncomingRecord = std::variant<uint8_t, MakApiFrame>;

inline std::vector<uint8_t> encodeMakApiFrame(uint8_t command, std::span<const uint8_t> payload) {
    if (payload.size() > UINT16_MAX) {
        return {};
    }

    const auto length = static_cast<uint16_t>(payload.size());
    std::vector<uint8_t> frame;
    frame.reserve(payload.size() + 5);
    frame.insert(frame.end(), {0xDE, 0xAD,
        static_cast<uint8_t>(length & 0xFF), static_cast<uint8_t>(length >> 8), command});
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

class MakApiFrameDecoder {
public:
    std::vector<IncomingRecord> feed(uint8_t byte) {
        std::vector<IncomingRecord> records;
        consume(byte, records);
        return records;
    }

    void reset() {
        m_candidate.clear();
    }

private:
    static constexpr size_t MAX_PAYLOAD_SIZE = 4096;
    std::vector<uint8_t> m_candidate;

    void consume(uint8_t byte, std::vector<IncomingRecord>& records) {
        if (m_candidate.empty()) {
            if (byte == 0xDE) {
                m_candidate.push_back(byte);
            } else {
                records.emplace_back(byte);
            }
            return;
        }

        m_candidate.push_back(byte);
        if (m_candidate.size() == 2 && m_candidate[1] != 0xAD) {
            m_candidate.clear();
            records.emplace_back(uint8_t{0xDE});
            consume(byte, records);
            return;
        }

        if (m_candidate.size() < 4) {
            return;
        }

        const size_t payloadSize = static_cast<size_t>(m_candidate[2]) |
            (static_cast<size_t>(m_candidate[3]) << 8);
        if (payloadSize > MAX_PAYLOAD_SIZE) {
            std::vector<uint8_t> tail(m_candidate.begin() + 1, m_candidate.end());
            m_candidate.clear();
            records.emplace_back(uint8_t{0xDE});
            for (const uint8_t pending : tail) {
                consume(pending, records);
            }
            return;
        }

        const size_t frameSize = payloadSize + 5;
        if (m_candidate.size() < frameSize) {
            return;
        }

        MakApiFrame frame{m_candidate[4], {}};
        frame.payload.assign(m_candidate.begin() + 5, m_candidate.end());
        m_candidate.clear();
        records.emplace_back(std::move(frame));
    }
};

inline std::optional<uint32_t> decodeMakApiU32(std::string_view payload) {
    if (payload.size() != sizeof(uint32_t)) {
        return std::nullopt;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < sizeof(uint32_t); ++i) {
        value |= static_cast<uint32_t>(static_cast<uint8_t>(payload[i])) << (i * 8);
    }
    return value;
}

inline std::string formatFirmwareVersionString(uint32_t version) {
    if (version == 0) {
        return "";
    }
    if (version >= 1000) {
        const uint32_t major = version / 1000;
        const uint32_t build = version % 1000;
        char buf[32]{};
        const int len = std::snprintf(buf, sizeof(buf), "V%u.%03u", major, build);
        return len > 0 ? std::string(buf, static_cast<size_t>(len)) : "";
    }
    return "V" + std::to_string(version);
}

inline std::string formatMakApiVersion(uint32_t version) {
    const std::string formatted = formatFirmwareVersionString(version);
    return formatted.empty() ? std::string{} : "km.MAKCU " + formatted;
}

inline std::optional<std::vector<uint8_t>> translateMakApiCommand(std::string_view command) {
    const size_t open = command.find('(');
    const size_t close = command.rfind(')');
    if (open == std::string_view::npos || close != command.size() - 1 || close <= open) {
        return std::nullopt;
    }
    const std::string_view name = command.substr(0, open);
    const std::string_view args = command.substr(open + 1, close - open - 1);
    std::vector<int32_t> values;
    if (!args.empty()) {
        size_t start = 0;
        while (start <= args.size()) {
            const size_t comma = args.find(',', start);
            const size_t end = comma == std::string_view::npos ? args.size() : comma;
            int32_t value = 0;
            const auto [parsedEnd, error] = std::from_chars(args.data() + start, args.data() + end, value);
            if (error != std::errc{} || parsedEnd != args.data() + end) {
                return std::nullopt;
            }
            values.push_back(value);
            if (comma == std::string_view::npos) {
                break;
            }
            start = comma + 1;
        }
    }

    constexpr std::array<std::string_view, 5> buttons = {
        "km.left", "km.right", "km.middle", "km.side1", "km.side2"};
    for (uint8_t i = 0; i < buttons.size(); ++i) {
        if (name == buttons[i] && values.size() == 1 && (values[0] == 0 || values[0] == 1)) {
            return std::vector<uint8_t>{static_cast<uint8_t>(0x11 + i), static_cast<uint8_t>(values[0])};
        }
    }
    if (name == "km.ms1" && values.size() == 1 && (values[0] == 0 || values[0] == 1)) {
        return std::vector<uint8_t>{0x14, static_cast<uint8_t>(values[0])};
    }
    if (name == "km.ms2" && values.size() == 1 && (values[0] == 0 || values[0] == 1)) {
        return std::vector<uint8_t>{0x15, static_cast<uint8_t>(values[0])};
    }

    constexpr std::array<std::pair<std::string_view, uint8_t>, 7> locks = {{
        {"km.lock_ml", 0}, {"km.lock_mr", 1}, {"km.lock_mm", 2},
        {"km.lock_ms1", 3}, {"km.lock_ms2", 4}, {"km.lock_mx", 5}, {"km.lock_my", 8}}};
    for (const auto& [lockName, target] : locks) {
        if (name == lockName && values.size() == 1 && (values[0] == 0 || values[0] == 1)) {
            return std::vector<uint8_t>{0x60, target, static_cast<uint8_t>(values[0])};
        }
    }

    if (name == "km.move" && (values.size() == 2 || values.size() == 3 || values.size() == 5 || values.size() == 7) &&
        std::all_of(values.begin(), values.begin() + 2, [](int32_t value) {
            return value >= -32768 && value <= 32767;
        })) {
        const auto x = static_cast<uint16_t>(static_cast<int16_t>(values[0]));
        const auto y = static_cast<uint16_t>(static_cast<int16_t>(values[1]));
        return std::vector<uint8_t>{0x18, static_cast<uint8_t>(x), static_cast<uint8_t>(x >> 8),
            static_cast<uint8_t>(y), static_cast<uint8_t>(y >> 8)};
    }
    if (name == "km.wheel" && values.size() == 1 && values[0] >= -32768 && values[0] <= 32767) {
        const auto delta = static_cast<uint16_t>(static_cast<int16_t>(values[0]));
        return std::vector<uint8_t>{0x19, static_cast<uint8_t>(delta), static_cast<uint8_t>(delta >> 8)};
    }
    if (name == "km.buttons" && values.size() == 1 && (values[0] == 0 || values[0] == 1)) {
        // INPUT_STREAM (0x52) expects [kind:u8=1(mouse), enabled:u8].
        return std::vector<uint8_t>{0x52, 1, static_cast<uint8_t>(values[0])};
    }
    return std::nullopt;
}

inline std::string_view stripPromptPrefix(std::string_view line) {
    while (line.starts_with(">>> ")) {
        line.remove_prefix(4);
    }
    if (line == ">>>") {
        return {};
    }
    return line;
}

} // namespace detail
} // namespace makcu
