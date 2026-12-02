#include "makcu.h"
#include "makcu_c.h"
#include "../makcu-cpp/src/makcu_protocol.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <vector>

int main() {
    using namespace makcu::detail;

    // 1. Frame encoding & decoding
    const std::array<uint8_t, 3> payload{0x01, 0x02, 0x03};
    const auto encoded = encodeMakApiFrame(0x52, payload);
    assert((encoded == std::vector<uint8_t>{0xDE, 0xAD, 0x03, 0x00, 0x52, 1, 2, 3}));

    MakApiFrameDecoder decoder;
    std::vector<IncomingRecord> records;
    for (const auto byte : encoded) {
        auto decoded = decoder.feed(byte);
        records.insert(records.end(), decoded.begin(), decoded.end());
    }
    assert(records.size() == 1);
    const auto* frame = std::get_if<MakApiFrame>(&records[0]);
    assert(frame && frame->command == 0x52 && frame->payload == std::vector<uint8_t>(payload.begin(), payload.end()));

    // 2. Interleaved text + MAK_API frame + trailing byte
    auto text = decoder.feed('k');
    assert(text.size() == 1 && std::get<uint8_t>(text[0]) == 'k');

    MakApiFrameDecoder concatenated;
    std::vector<uint8_t> stream{0x78};
    stream.insert(stream.end(), encoded.begin(), encoded.end());
    stream.push_back(0x79);
    records.clear();
    for (const auto byte : stream) {
        auto decoded = concatenated.feed(byte);
        records.insert(records.end(), decoded.begin(), decoded.end());
    }
    assert(records.size() == 3);
    assert(std::get<uint8_t>(records[0]) == 0x78);
    assert(std::get_if<MakApiFrame>(&records[1]) != nullptr);
    assert(std::get<uint8_t>(records[2]) == 0x79);

    // 3. Oversized length resync & false 0xDE resync
    MakApiFrameDecoder invalidLength;
    records.clear();
    for (const uint8_t byte : std::array<uint8_t, 6>{0xDE, 0xAD, 0xFF, 0xFF, 'x', '\n'}) {
        auto decoded = invalidLength.feed(byte);
        records.insert(records.end(), decoded.begin(), decoded.end());
    }
    assert(!records.empty());

    MakApiFrameDecoder falseHeader;
    records.clear();
    for (const uint8_t byte : std::array<uint8_t, 7>{0xDE, 0xDE, 0xAD, 0x00, 0x00, 0x02, 0x00}) {
        auto decoded = falseHeader.feed(byte);
        records.insert(records.end(), decoded.begin(), decoded.end());
    }
    assert(records.size() == 3);
    assert(std::get<uint8_t>(records[0]) == 0xDE);
    const auto* resyncFrame = std::get_if<MakApiFrame>(&records[1]);
    assert(resyncFrame && resyncFrame->command == 0x02 && resyncFrame->payload.empty());
    assert(std::get<uint8_t>(records[2]) == 0x00);

    // 4. MAK_API translation (buttons, locks, move, wheel, 2-byte INPUT_STREAM)
    const auto btnEnable = translateMakApiCommand("km.buttons(1)");
    assert(btnEnable && (*btnEnable == std::vector<uint8_t>{0x52, 1, 1}));
    const auto btnDisable = translateMakApiCommand("km.buttons(0)");
    assert(btnDisable && (*btnDisable == std::vector<uint8_t>{0x52, 1, 0}));

    const auto legacyButtonMask = static_cast<uint8_t>(
        (1u << static_cast<uint8_t>(makcu::MouseButton::LEFT)) |
        (1u << static_cast<uint8_t>(makcu::MouseButton::MIDDLE)));
    assert(legacyButtonMask == 0x05);
    assert((legacyButtonMask & 0x18) == 0); // Left + middle must not report side buttons.

    const auto side1 = translateMakApiCommand("km.side1(1)");
    assert(side1 && (*side1 == std::vector<uint8_t>{0x14, 1}));
    const auto legacyMs2 = translateMakApiCommand("km.ms2(0)");
    assert(legacyMs2 && (*legacyMs2 == std::vector<uint8_t>{0x15, 0}));

    const auto lockY = translateMakApiCommand("km.lock_my(1)");
    assert(lockY && (*lockY == std::vector<uint8_t>{0x60, 8, 1}));

    const auto moveCmd = translateMakApiCommand("km.move(-10,20,5,1,2)");
    assert(moveCmd && (*moveCmd == std::vector<uint8_t>{0x18, 0xF6, 0xFF, 0x14, 0x00}));
    assert(!translateMakApiCommand("km.move(40000,0)").has_value());

    const auto modernMove = translateMakApiCommand("km.move(25,25)");
    assert(modernMove && (*modernMove == std::vector<uint8_t>{0x18, 25, 0, 25, 0}));
    const auto button1 = translateMakApiCommand("km.left(1)");
    const auto button2 = translateMakApiCommand("km.right(1)");
    const auto side1 = translateMakApiCommand("km.ms1(1)");
    const auto side2 = translateMakApiCommand("km.ms2(1)");
    assert(button1 && (*button1 == std::vector<uint8_t>{0x11, 1}));
    assert(button2 && (*button2 == std::vector<uint8_t>{0x12, 1}));
    assert(side1 && (*side1 == std::vector<uint8_t>{0x14, 1}));
    assert(side2 && (*side2 == std::vector<uint8_t>{0x15, 1}));

    const auto wheelCmd = translateMakApiCommand("km.wheel(-1)");
    assert(wheelCmd && (*wheelCmd == std::vector<uint8_t>{0x19, 0xFF, 0xFF}));

    // 5. Version decoding & prompt stripping
    const std::string verBytes("\xAA\x10\x00\x00", 4); // 0x10AA = 4266 -> V4.266
    const auto ver = decodeMakApiU32(verBytes);
    assert(ver && *ver == 4266);
    assert(formatFirmwareVersionString(*ver) == "V4.266");
    assert(formatFirmwareVersionString(30) == "V30");
    assert(formatMakApiVersion(*ver) == "km.MAKCU V4.266");
    assert(formatMakApiVersion(30) == "km.MAKCU V30");

    assert(stripPromptPrefix(">>> km.MAKCU") == "km.MAKCU");
    assert(stripPromptPrefix(">>> >>> 1") == "1");
    assert(stripPromptPrefix(">>>").empty());

    // 6. C++ / C API surface checks (offline)
    makcu::Device dev;
    assert(!dev.isConnected());
    assert(dev.getApiMode() == makcu::ApiMode::AUTO);
    assert(dev.getFirmwareVersion().empty());
    assert(dev.getFirmwareVersionNumber() == 0);
    assert(dev.getApiVersion() == 0);
    assert(dev.getDeviceKinds() == 0);
    assert(!dev.mouseButtonState(makcu::MouseButton::UNKNOWN));
    assert(!dev.mouseDown(makcu::MouseButton::UNKNOWN));
    assert(!dev.connect("NONEXISTENT_COM_999", true, makcu::ApiMode::MAK_API));
    assert(dev.getStatus() == makcu::ConnectionStatus::CONNECTION_ERROR);
    dev.disconnect();
    assert(dev.getStatus() == makcu::ConnectionStatus::DISCONNECTED);
    assert(dev.getApiMode() == makcu::ApiMode::AUTO);

    makcu_device_t* cdev = makcu_device_create();
    assert(cdev != nullptr);
    makcu_api_mode_t mode = MAKCU_API_MAK_API;
    assert(makcu_get_api_mode(cdev, &mode) == MAKCU_SUCCESS);
    assert(mode == MAKCU_API_AUTO);
    char fwStr[64]{};
    assert(makcu_get_firmware_version(cdev, fwStr, sizeof(fwStr)) == MAKCU_ERROR_CONNECTION_FAILED);
    uint32_t fwNum = 99;
    assert(makcu_get_firmware_version_number(cdev, &fwNum) == MAKCU_SUCCESS && fwNum == 0);
    uint32_t apiVer = 99;
    assert(makcu_get_api_version(cdev, &apiVer) == MAKCU_SUCCESS && apiVer == 0);
    uint8_t kinds = 99;
    assert(makcu_get_device_kinds(cdev, &kinds) == MAKCU_SUCCESS && kinds == 0);
    assert(makcu_connect_with_api(cdev, "NONEXISTENT_COM_999", static_cast<makcu_api_mode_t>(99)) ==
           MAKCU_ERROR_INVALID_PARAMETER);
    makcu_device_destroy(cdev);

    return 0;
}
