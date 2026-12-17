//
// Copyright (C) 2022 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "cuttlefish/host/commands/cvd_send_sms/sms_sender.h"

#include <stdint.h>
#include <sys/socket.h>

#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/result/result_matchers.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

class SmsSenderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Result<std::pair<Fd, Fd>, int> pair =
        Fd::SocketPair(AF_LOCAL, SOCK_STREAM, 0);
    CHECK(pair.has_value()) << pair.error();
    std::tie(client_fd_, fake_server_fd_) = std::move(*pair);
    CHECK(client_fd_.IsOpen());
    CHECK(fake_server_fd_.IsOpen());
  }

  void AssertCommandIsSent(absl::string_view expected_command) {
    std::stringstream ss;
    std::vector<char> buffer(4096);
    Result<uint64_t> bytes_read;
    do {
      bytes_read = fake_server_fd_.Read(buffer.data(), buffer.size());
      ASSERT_THAT(bytes_read, IsOk());
      ss << std::string(buffer.data(), *bytes_read);
    } while (buffer[*bytes_read - 1] != '\r');
    EXPECT_EQ(ss.str(), expected_command);
  }

  Fd client_fd_;
  Fd fake_server_fd_;
};

TEST_F(SmsSenderTest, InvalidContentFails) {
  SmsSender sender(std::move(client_fd_));

  EXPECT_FALSE(sender.Send("", "+16501234567"));
}

TEST_F(SmsSenderTest, ValidContentSucceeds) {
  SmsSender sender(std::move(client_fd_));

  EXPECT_TRUE(sender.Send("hellohello", "+16501234567"));

  AssertCommandIsSent(
      "REM0AT+REMOTESMS=0001000b916105214365f700000ae8329bfd4697d9ec37\r");
}

TEST_F(SmsSenderTest, NonDefaultModemIdValueSucceeds) {
  SmsSender sender(std::move(client_fd_));

  EXPECT_TRUE(sender.Send("hellohello", "+16501234567", 1));

  AssertCommandIsSent(
      "REM1AT+REMOTESMS=0001000b916105214365f700000ae8329bfd4697d9ec37\r");
}

}  // namespace
}  // namespace cuttlefish
