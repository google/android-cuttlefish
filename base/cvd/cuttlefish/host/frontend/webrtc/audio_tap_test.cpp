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

#include "cuttlefish/host/frontend/webrtc/audio_tap.h"

#include <gtest/gtest.h>
#include <stdlib.h>
#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace cuttlefish {
namespace {

class AudioTapTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string tmpl =
        (std::filesystem::temp_directory_path() / "audio_tap_test_XXXXXX")
            .string();
    char* const created = mkdtemp(tmpl.data());
    ASSERT_NE(created, nullptr);
    temp_dir_ = created;
    tap_dir_ = temp_dir_ / "audio_tap";
    ASSERT_TRUE(std::filesystem::create_directory(tap_dir_));
  }

  void TearDown() override {
    if (!temp_dir_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(temp_dir_, ec);
    }
  }

  void WriteFile(const std::filesystem::path& path,
                 const std::string& content) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ASSERT_TRUE(ofs.good());
  }

  void WriteTapFile(const std::string& name, const std::string& content) {
    WriteFile(tap_dir_ / name, content);
  }

  std::string ReadTapFile(const std::string& name) {
    std::ifstream ifs(tap_dir_ / name, std::ios::binary);
    EXPECT_TRUE(ifs.is_open());
    return std::string(std::istreambuf_iterator<char>(ifs),
                       std::istreambuf_iterator<char>());
  }

  std::filesystem::path temp_dir_;
  std::filesystem::path tap_dir_;
};

TEST_F(AudioTapTest, PlaybackCaptureWritesPcmAndMeta) {
  WriteTapFile("capture_enable", "tok1\n");
  AudioTap tap(tap_dir_);

  const std::vector<int16_t> samples = {100, -100, 200, -200, 300, -300};
  tap.OnPlayback(/*stream_id=*/4, /*sample_rate=*/48000, /*channels=*/2,
                 /*bits_per_sample=*/16,
                 reinterpret_cast<const uint8_t*>(samples.data()),
                 samples.size() * sizeof(int16_t), /*pcm_device_id=*/2);

  const std::string pcm = ReadTapFile("playback_stream_4.pcm");
  ASSERT_EQ(pcm.size(), samples.size() * sizeof(int16_t));
  EXPECT_EQ(std::memcmp(pcm.data(), samples.data(), pcm.size()), 0);

  const std::string meta = ReadTapFile("playback_stream_4.meta");
  EXPECT_NE(meta.find("stream_id=4\n"), std::string::npos);
  EXPECT_NE(meta.find("pcm_device_id=2\n"), std::string::npos);
  EXPECT_NE(meta.find("sample_rate=48000\n"), std::string::npos);
  EXPECT_NE(meta.find("channels=2\n"), std::string::npos);
  EXPECT_NE(meta.find("bits_per_sample=16\n"), std::string::npos);
}

TEST_F(AudioTapTest, LiveToggleAndReloadWithZeroPollInterval) {
  AudioTap tap(tap_dir_, /*active_poll_interval=*/std::chrono::milliseconds(0),
               /*absent_poll_interval=*/std::chrono::milliseconds(0));

  const std::vector<int16_t> s1 = {10, 20};
  tap.OnPlayback(1, 48000, 1, 16, reinterpret_cast<const uint8_t*>(s1.data()),
                 s1.size() * sizeof(int16_t));
  EXPECT_FALSE(std::filesystem::exists(tap_dir_ / "playback_stream_1.pcm"));

  WriteTapFile("capture_enable", "tok1\n");
  tap.OnPlayback(1, 48000, 1, 16, reinterpret_cast<const uint8_t*>(s1.data()),
                 s1.size() * sizeof(int16_t));
  EXPECT_EQ(ReadTapFile("playback_stream_1.pcm").size(),
            s1.size() * sizeof(int16_t));

  // Changing the token restarts capture and truncates the previous recording.
  WriteTapFile("capture_enable", "tok2\n");
  const std::vector<int16_t> s2 = {30, 40, 50};
  tap.OnPlayback(1, 48000, 1, 16, reinterpret_cast<const uint8_t*>(s2.data()),
                 s2.size() * sizeof(int16_t));
  const std::string pcm = ReadTapFile("playback_stream_1.pcm");
  ASSERT_EQ(pcm.size(), s2.size() * sizeof(int16_t));
  EXPECT_EQ(std::memcmp(pcm.data(), s2.data(), pcm.size()), 0);
}

TEST_F(AudioTapTest, LoopbackAfterLongPreRollPreservesContiguousSamples) {
  WriteTapFile("loopback_enable", "tok1\n");
  AudioTap tap(tap_dir_);

  constexpr uint32_t kRate = 1000;
  std::vector<int16_t> preroll(kRate * 3);
  for (size_t i = 0; i < preroll.size(); ++i) {
    preroll[i] = static_cast<int16_t>(i);
  }
  tap.OnPlayback(/*stream_id=*/1, kRate, /*channels=*/1, /*bits_per_sample=*/16,
                 reinterpret_cast<const uint8_t*>(preroll.data()),
                 preroll.size() * sizeof(int16_t));

  std::vector<int16_t> rx1(100, 0);
  ASSERT_TRUE(tap.FillCapture(/*stream_id=*/0,
                              reinterpret_cast<uint8_t*>(rx1.data()),
                              rx1.size() * sizeof(int16_t), kRate, 1, 16));

  std::vector<int16_t> more(200);
  for (size_t i = 0; i < more.size(); ++i) {
    more[i] = static_cast<int16_t>(preroll.size() + i);
  }
  tap.OnPlayback(/*stream_id=*/1, kRate, /*channels=*/1, /*bits_per_sample=*/16,
                 reinterpret_cast<const uint8_t*>(more.data()),
                 more.size() * sizeof(int16_t));

  std::vector<int16_t> rx2(300, 0);
  ASSERT_TRUE(tap.FillCapture(/*stream_id=*/0,
                              reinterpret_cast<uint8_t*>(rx2.data()),
                              rx2.size() * sizeof(int16_t), kRate, 1, 16));

  const int16_t start = rx1.front();
  for (size_t i = 0; i < rx1.size(); ++i) {
    EXPECT_EQ(rx1[i], static_cast<int16_t>(start + i));
  }
  for (size_t i = 0; i < rx2.size(); ++i) {
    EXPECT_EQ(rx2[i], static_cast<int16_t>(start + rx1.size() + i));
  }
}

TEST_F(AudioTapTest, LoopbackCaptureStopRestoresPreRollLimit) {
  WriteTapFile("loopback_enable", "tok1\n");
  AudioTap tap(tap_dir_);

  constexpr uint32_t kRate = 1000;
  const auto push_range = [&](int16_t begin, size_t count) {
    std::vector<int16_t> pcm(count);
    for (size_t i = 0; i < count; ++i) {
      pcm[i] = static_cast<int16_t>(begin + i);
    }
    tap.OnPlayback(/*stream_id=*/1, kRate, /*channels=*/1,
                   /*bits_per_sample=*/16,
                   reinterpret_cast<const uint8_t*>(pcm.data()),
                   pcm.size() * sizeof(int16_t));
  };

  push_range(0, 100);
  std::vector<int16_t> rx1(50, 0);
  ASSERT_TRUE(tap.FillCapture(/*stream_id=*/0,
                              reinterpret_cast<uint8_t*>(rx1.data()),
                              rx1.size() * sizeof(int16_t), kRate, 1, 16));
  EXPECT_EQ(rx1.front(), 0);

  push_range(100, 500);
  tap.OnStreamStopped(/*stream_id=*/0);
  push_range(600, 1000);

  std::vector<int16_t> rx2(200, 0);
  ASSERT_TRUE(tap.FillCapture(/*stream_id=*/0,
                              reinterpret_cast<uint8_t*>(rx2.data()),
                              rx2.size() * sizeof(int16_t), kRate, 1, 16));
  EXPECT_EQ(rx2.front(), 1400);
  EXPECT_EQ(rx2.back(), 1599);
}

TEST_F(AudioTapTest, InjectMicPerStreamOffsetResetsOnStopAndRejectsOversized) {
  AudioTap tap(tap_dir_);

  // Valid 2-frame stereo S16 pattern wraps cleanly per stream and resets on
  // OnStreamStopped.
  const std::vector<int16_t> pattern = {11, 22, 33, 44};
  const std::string raw(reinterpret_cast<const char*>(pattern.data()),
                        pattern.size() * sizeof(int16_t));
  WriteTapFile("inject_mic.pcm", raw);

  std::vector<int16_t> out0(2, 0);
  ASSERT_TRUE(tap.FillCapture(/*stream_id=*/0,
                              reinterpret_cast<uint8_t*>(out0.data()),
                              out0.size() * sizeof(int16_t), 48000, 2, 16));
  EXPECT_EQ(out0, (std::vector<int16_t>{11, 22}));

  // Concurrent stream 1 starts independently at offset 0.
  std::vector<int16_t> out1(2, 0);
  ASSERT_TRUE(tap.FillCapture(/*stream_id=*/1,
                              reinterpret_cast<uint8_t*>(out1.data()),
                              out1.size() * sizeof(int16_t), 48000, 2, 16));
  EXPECT_EQ(out1, (std::vector<int16_t>{11, 22}));

  // Stopping stream 0 resets its offset back to frame 0.
  tap.OnStreamStopped(/*stream_id=*/0);
  std::vector<int16_t> out0_again(6, 0);
  ASSERT_TRUE(tap.FillCapture(
      /*stream_id=*/0, reinterpret_cast<uint8_t*>(out0_again.data()),
      out0_again.size() * sizeof(int16_t), 48000, 2, 16));
  EXPECT_EQ(out0_again, (std::vector<int16_t>{11, 22, 33, 44, 11, 22}));

  // Inject-only mode does not require playback copying.
  EXPECT_FALSE(tap.WantsPlayback());

  // Replace with an oversized sparse file (>8 MiB) on a fresh tap instance.
  const std::filesystem::path big_path = tap_dir_ / "inject_mic.pcm";
  std::filesystem::remove(big_path);
  {
    std::ofstream ofs(big_path, std::ios::binary);
    ofs.seekp(9 * 1024 * 1024);
    ofs.put('\0');
  }
  AudioTap tap2(tap_dir_);
  std::vector<uint8_t> buf(16, 0xAA);
  EXPECT_FALSE(
      tap2.FillCapture(/*stream_id=*/0, buf.data(), buf.size(), 48000, 2, 16));
}

TEST_F(AudioTapTest, RejectsSymlinkControlAndInjectFiles) {
  const std::filesystem::path target = temp_dir_ / "outside.txt";
  WriteFile(target, "secret");
  ASSERT_EQ(symlink(target.c_str(), (tap_dir_ / "capture_enable").c_str()), 0);
  ASSERT_EQ(symlink(target.c_str(), (tap_dir_ / "inject_mic.pcm").c_str()), 0);

  AudioTap tap(tap_dir_);
  const std::vector<int16_t> samples = {1, 2, 3, 4};
  tap.OnPlayback(1, 48000, 2, 16,
                 reinterpret_cast<const uint8_t*>(samples.data()),
                 samples.size() * sizeof(int16_t));
  EXPECT_FALSE(std::filesystem::exists(tap_dir_ / "playback_stream_1.pcm"));

  std::vector<uint8_t> buf(16, 0);
  EXPECT_FALSE(
      tap.FillCapture(/*stream_id=*/0, buf.data(), buf.size(), 48000, 2, 16));
}

}  // namespace
}  // namespace cuttlefish
