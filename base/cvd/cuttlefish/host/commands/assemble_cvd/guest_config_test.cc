/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::Eq;
using ::testing::Optional;
using ::testing::SizeIs;

bool WriteFile(const std::string& path, const std::string& contents) {
  std::ofstream out(path);
  out << contents;
  return out.good();
}

TEST(GuestConfigTest, ParsePresetFieldsFromTextProto) {
  const std::string path =
      testing::TempDir() + "/cuttlefish-guest-config-presets.txtpb";
  ASSERT_TRUE(WriteFile(path, R"(
device_type: Phone
graphics {
  displays {
    width: 450
    height: 450
    dpi: 160
  }
  displays {
    width: 1920
    height: 1080
    dpi: 140
    refresh_rate_hz: 90
  }
}
input {
  touchpads {
    width: 420
    height: 70
    type: TOUCHPAD_TYPE_TOUCH_NAVIGATION
  }
  touchpads {
    width: 1600
    height: 900
  }
}
storage {
  blank_data_image_mb: 16384
  use_sdcard: false
}
virtualization {
  memory_mb: 1536
}
services {
  vhal_proxy_server_enabled: true
}
)"));

  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());

  ASSERT_THAT(config.displays, SizeIs(2));
  EXPECT_EQ(config.displays[0].width, 450);
  EXPECT_EQ(config.displays[0].height, 450);
  EXPECT_EQ(config.displays[0].dpi, 160);
  EXPECT_EQ(config.displays[0].refresh_rate_hz, 60);
  EXPECT_EQ(config.displays[1].width, 1920);
  EXPECT_EQ(config.displays[1].height, 1080);
  EXPECT_EQ(config.displays[1].dpi, 140);
  EXPECT_EQ(config.displays[1].refresh_rate_hz, 90);

  ASSERT_THAT(config.touchpads, SizeIs(2));
  EXPECT_EQ(config.touchpads[0].width, 420);
  EXPECT_EQ(config.touchpads[0].height, 70);
  EXPECT_EQ(config.touchpads[0].type,
            CuttlefishConfig::TouchpadConfig::Type::kTouchNavigation);
  EXPECT_EQ(config.touchpads[1].width, 1600);
  EXPECT_EQ(config.touchpads[1].height, 900);
  EXPECT_EQ(config.touchpads[1].type,
            CuttlefishConfig::TouchpadConfig::Type::kTouchpad);

  EXPECT_EQ(config.blank_data_image_mb, 16384);
  EXPECT_THAT(config.use_sdcard, Optional(false));
  EXPECT_THAT(config.memory_mb, Optional(1536));
  EXPECT_THAT(config.vhal_proxy_server_enabled, Optional(true));
}

TEST(GuestConfigTest, EmptyTextProtoLeavesPresetDefaultsUnset) {
  const std::string path =
      testing::TempDir() + "/cuttlefish-guest-config-empty.txtpb";
  ASSERT_TRUE(WriteFile(path, ""));

  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());

  EXPECT_TRUE(config.displays.empty());
  EXPECT_TRUE(config.touchpads.empty());
  EXPECT_EQ(config.use_sdcard, std::nullopt);
  EXPECT_EQ(config.memory_mb, std::nullopt);
  EXPECT_EQ(config.vhal_proxy_server_enabled, std::nullopt);
}

TEST(GuestConfigTest, RejectsInvalidPresetValues) {
  const std::vector<std::string> invalid_configs = {
      "input { touchpads { width: 0 height: 70 } }",
      "graphics { displays { width: 450 height: 0 } }",
      "graphics { displays { width: 450 height: 450 dpi: 0 } }",
      "graphics { displays { width: 450 height: 450 refresh_rate_hz: -1 } }",
      "virtualization { memory_mb: -128 }",
  };

  for (size_t i = 0; i < invalid_configs.size(); ++i) {
    const std::string path = testing::TempDir() +
                             "/cuttlefish-guest-config-invalid-" +
                             std::to_string(i) + ".txtpb";
    ASSERT_TRUE(WriteFile(path, invalid_configs[i]));
    GuestConfig config;
    EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError())
        << "Expected error for: " << invalid_configs[i];
  }
}

std::string WriteTempGuestConfig(std::string_view content,
                                 std::string_view suffix = ".txtpb") {
  const std::string path =
      ::testing::TempDir() + "/" +
      ::testing::UnitTest::GetInstance()->current_test_info()->name() +
      std::string(suffix);
  std::ofstream out(path);
  out << content;
  out.close();
  return path;
}

TEST(GuestConfigTest, ParseTextProtoNoDiceHandover) {
  const std::string path = WriteTempGuestConfig("device_type: Auto\n");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_EQ(config.open_dice, std::nullopt);
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverAcpiTable) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
      size: 0x10000
    }
    acpi_table: "acpi_table_dice.img"
  }
}
)");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  ASSERT_TRUE(config.open_dice.has_value());
  EXPECT_EQ(config.open_dice->memory_addr, uint64_t{0x9D1C3000});
  EXPECT_EQ(config.open_dice->memory_size, uint64_t{0x10000});
  EXPECT_THAT(config.open_dice->acpi_table,
              Optional(Eq("acpi_table_dice.img")));
  EXPECT_EQ(config.open_dice->device_tree_overlay, std::nullopt);
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverDeviceTreeOverlay) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
      size: 0x10000
    }
    device_tree_overlay: "device_tree_dice.img"
  }
}
)");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  ASSERT_TRUE(config.open_dice.has_value());
  EXPECT_EQ(config.open_dice->memory_addr, uint64_t{0x9D1C3000});
  EXPECT_EQ(config.open_dice->memory_size, uint64_t{0x10000});
  EXPECT_EQ(config.open_dice->acpi_table, std::nullopt);
  EXPECT_THAT(config.open_dice->device_tree_overlay,
              Optional(Eq("device_tree_dice.img")));
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverMissingMemoryFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    acpi_table: "acpi_table_dice.img"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverMissingAddrFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      size: 0x10000
    }
    acpi_table: "acpi_table_dice.img"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverMissingSizeFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
    }
    acpi_table: "acpi_table_dice.img"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverZeroSizeFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
      size: 0x0
    }
    acpi_table: "acpi_table_dice.img"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverMissingFirmwareTableFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
      size: 0x10000
    }
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverEmptyAcpiTableFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
      size: 0x10000
    }
    acpi_table: ""
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoDiceHandoverEmptyDeviceTreeOverlayFails) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  open_dice {
    memory {
      addr: 0x9D1C3000
      size: 0x10000
    }
    device_tree_overlay: ""
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtNoDiceHandover) {
  const std::string path = WriteTempGuestConfig("config=auto\n", ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_EQ(config.open_dice, std::nullopt);
}

TEST(GuestConfigTest, ParseTxtDiceHandoverAcpiTable) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1C3000\n"
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  ASSERT_TRUE(config.open_dice.has_value());
  EXPECT_EQ(config.open_dice->memory_addr, uint64_t{0x9D1C3000});
  EXPECT_EQ(config.open_dice->memory_size, uint64_t{0x10000});
  EXPECT_THAT(config.open_dice->acpi_table,
              Optional(Eq("acpi_table_dice.img")));
  EXPECT_EQ(config.open_dice->device_tree_overlay, std::nullopt);
}

TEST(GuestConfigTest, ParseTxtDiceHandoverDeviceTreeOverlay) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0X9D1C3000\n"
      "open_dice_memory_size=0X10000\n"
      "open_dice_device_tree_overlay=device_tree_dice.img\n",
      ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  ASSERT_TRUE(config.open_dice.has_value());
  EXPECT_EQ(config.open_dice->memory_addr, uint64_t{0x9D1C3000});
  EXPECT_EQ(config.open_dice->memory_size, uint64_t{0x10000});
  EXPECT_EQ(config.open_dice->acpi_table, std::nullopt);
  EXPECT_THAT(config.open_dice->device_tree_overlay,
              Optional(Eq("device_tree_dice.img")));
}

TEST(GuestConfigTest, ParseTxtDiceHandoverUnprefixedHex) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=9D1C3000\n"
      "open_dice_memory_size=10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  ASSERT_TRUE(config.open_dice.has_value());
  EXPECT_EQ(config.open_dice->memory_addr, uint64_t{0x9D1C3000});
  EXPECT_EQ(config.open_dice->memory_size, uint64_t{0x10000});
}

TEST(GuestConfigTest, ParseTxtDiceHandoverPartialMissingSizeFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1C3000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverPartialMissingAddrFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverMissingFirmwareTableFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1C3000\n"
      "open_dice_memory_size=0x10000\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverBothFirmwareTablesFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1C3000\n"
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n"
      "open_dice_device_tree_overlay=device_tree_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverInvalidHexFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1G3000\n"
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverNegativeAddrFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=-1\n"
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverEmptyAddrFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=\n"
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverZeroSizeFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1C3000\n"
      "open_dice_memory_size=0x0\n"
      "open_dice_acpi_table=acpi_table_dice.img\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtDiceHandoverEmptyFirmwareTableFails) {
  const std::string path = WriteTempGuestConfig(
      "open_dice_memory_addr=0x9D1C3000\n"
      "open_dice_memory_size=0x10000\n"
      "open_dice_acpi_table=\n",
      ".txt");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTxt(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoCrossDomainSharableQueryRingSupported) {
  const std::string path = WriteTempGuestConfig(R"(
graphics {
  cross_domain_sharable_query_ring_supported: true
}
)");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_TRUE(config.cross_domain_sharable_query_ring_supported);
}

TEST(GuestConfigTest, ParseTextProtoCrossDomainSharableQueryRingDefaultFalse) {
  const std::string path = WriteTempGuestConfig("device_type: Phone\n");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_FALSE(config.cross_domain_sharable_query_ring_supported);
}

TEST(GuestConfigTest, ParseTxtCrossDomainSharableQueryRingSupported) {
  const std::string path = WriteTempGuestConfig(
      "cross_domain_sharable_query_ring=supported\n", ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_TRUE(config.cross_domain_sharable_query_ring_supported);
}

TEST(GuestConfigTest, ParseTxtCrossDomainSharableQueryRingDefaultFalse) {
  const std::string path = WriteTempGuestConfig("config=phone\n", ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_FALSE(config.cross_domain_sharable_query_ring_supported);
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsoles) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  multiport_consoles {
    bluetooth: "bluetooth"
    nfc: "nfc"
  }
}
)");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_EQ(config.multiport_consoles.bluetooth(), "bluetooth");
  EXPECT_TRUE(config.multiport_consoles.uwb().empty());
  EXPECT_EQ(config.multiport_consoles.nfc(), "nfc");
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsolesDefaultUnset) {
  const std::string path = WriteTempGuestConfig("device_type: Phone\n");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_TRUE(config.multiport_consoles.bluetooth().empty());
  EXPECT_TRUE(config.multiport_consoles.uwb().empty());
  EXPECT_TRUE(config.multiport_consoles.nfc().empty());
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsolesEmptyTreatedAsUnset) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  multiport_consoles {
    bluetooth: ""
  }
}
)");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_TRUE(config.multiport_consoles.bluetooth().empty());
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsolesRejectsDuplicateNames) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  multiport_consoles {
    bluetooth: "radio"
    uwb: "radio"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsolesRejectsInvalidChars) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  multiport_consoles {
    uwb: "uwb,type=file"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsolesRejectsLeadingNonAlnum) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  multiport_consoles {
    bluetooth: "-bluetooth"
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTextProtoMultiportConsolesRejectsTrailingNonAlnum) {
  const std::string path = WriteTempGuestConfig(R"(
virtualization {
  multiport_consoles {
    bluetooth: "bluetooth."
  }
}
)");
  GuestConfig config;
  EXPECT_THAT(ParseGuestConfigTextProto(path, config), IsError());
}

TEST(GuestConfigTest, ParseTxtMultiportConsoles) {
  const std::string path = WriteTempGuestConfig(
      "multiport_consoles_bluetooth=bluetooth\n"
      "multiport_consoles_uwb=uwb\n"
      "multiport_consoles_nfc=nfc\n",
      ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_EQ(config.multiport_consoles.bluetooth(), "bluetooth");
  EXPECT_EQ(config.multiport_consoles.uwb(), "uwb");
  EXPECT_EQ(config.multiport_consoles.nfc(), "nfc");
}

TEST(GuestConfigTest, ParseTxtMultiportConsolesDefaultUnset) {
  const std::string path = WriteTempGuestConfig("config=phone\n", ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_TRUE(config.multiport_consoles.bluetooth().empty());
  EXPECT_TRUE(config.multiport_consoles.uwb().empty());
  EXPECT_TRUE(config.multiport_consoles.nfc().empty());
}

TEST(GuestConfigTest, ParseTxtMultiportConsolesEmptyTreatedAsUnset) {
  const std::string path =
      WriteTempGuestConfig("multiport_consoles_nfc=\n", ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_TRUE(config.multiport_consoles.nfc().empty());
}

TEST(GuestConfigTest, ParseTextProtoAmbientComputeServerBinary) {
  const std::string path = WriteTempGuestConfig(R"(
services {
  ambient_compute_server_binary: "bin/example_ambient_compute_server"
}
)");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_EQ(config.ambient_compute_server_binary,
            "bin/example_ambient_compute_server");
}

TEST(GuestConfigTest, ParseTextProtoAmbientComputeServerBinaryDefaultUnset) {
  const std::string path = WriteTempGuestConfig("device_type: Phone\n");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTextProto(path, config), IsOk());
  EXPECT_TRUE(config.ambient_compute_server_binary.empty());
}

TEST(GuestConfigTest, ParseTxtAmbientComputeServerBinary) {
  const std::string path = WriteTempGuestConfig(
      "ambient_compute_server_binary=bin/example_ambient_compute_server\n",
      ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_EQ(config.ambient_compute_server_binary,
            "bin/example_ambient_compute_server");
}

TEST(GuestConfigTest, ParseTxtAmbientComputeServerBinaryEmpty) {
  const std::string path =
      WriteTempGuestConfig("ambient_compute_server_binary=\n", ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_TRUE(config.ambient_compute_server_binary.empty());
}

TEST(GuestConfigTest, ParseTxtAmbientComputeServerBinaryDefaultUnset) {
  const std::string path = WriteTempGuestConfig("config=phone\n", ".txt");
  GuestConfig config;
  ASSERT_THAT(ParseGuestConfigTxt(path, config), IsOk());
  EXPECT_TRUE(config.ambient_compute_server_binary.empty());
}

}  // namespace
}  // namespace cuttlefish
