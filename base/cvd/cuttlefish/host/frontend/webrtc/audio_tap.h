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

#pragma once

#include <sys/types.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cuttlefish {

// Optional headless test harness bridge (<instance_dir>/audio_tap/) supporting:
// - Per-stream post-volume playback PCM capture (`capture_enable` ->
//   `playback_stream_<id>.pcm` + atomic `playback_stream_<id>.meta`; note that
//   capture is pre-mixer and does not include fade/balance/duck).
// - Deterministic host microphone PCM injection (`inject_mic.pcm`, written
//   atomically via rename, frame-aligned per-stream offset reset on stop).
// - Host-side playback-to-capture mono loopback (`loopback_enable`, locked to
//   the first active playback stream, bounded pre-roll up to 2 s).
//
// All filesystem polling and `inject_mic.pcm` reads execute off the audio
// mutexes so playback and capture threads never contend on disk I/O.
class AudioTap {
 public:
  explicit AudioTap(std::filesystem::path tap_dir,
                    std::chrono::milliseconds active_poll_interval =
                        std::chrono::milliseconds(50),
                    std::chrono::milliseconds absent_poll_interval =
                        std::chrono::milliseconds(250));

  void OnStreamStopped(uint32_t stream_id);
  void OnPlayback(uint32_t stream_id, uint32_t sample_rate, uint8_t channels,
                  uint8_t bits_per_sample, const uint8_t* data, size_t len,
                  std::optional<uint32_t> pcm_device_id = std::nullopt);
  bool FillCapture(uint32_t stream_id, uint8_t* dst, size_t len,
                   uint32_t sample_rate, uint8_t channels,
                   uint8_t bits_per_sample);

  // Fast lock-free check indicating whether playback capture or loopback is
  // currently active (or a config poll is due). Returns false when absent or
  // when only mic injection is active, avoiding unnecessary PCM copies.
  bool WantsPlayback() const;

 private:
  class ScopedFd {
   public:
    ScopedFd() = default;
    explicit ScopedFd(int fd) : fd_(fd) {}
    ~ScopedFd();

    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;

    ScopedFd(ScopedFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    ScopedFd& operator=(ScopedFd&& other) noexcept {
      if (this != &other) {
        reset(std::exchange(other.fd_, -1));
      }
      return *this;
    }

    int get() const { return fd_; }
    bool ok() const { return fd_ >= 0; }
    void reset(int new_fd = -1);

   private:
    int fd_ = -1;
  };

  struct OpenedRegularFile {
    ScopedFd fd;
    off_t size = 0;
    ino_t ino = 0;
    time_t mtime_sec = 0;
    long mtime_nsec = 0;
  };

  struct ControlFlag {
    bool enabled = false;
    ino_t ino = 0;
    std::string token;
  };

  struct CaptureStream {
    ScopedFd pcm_fd;
    std::optional<uint32_t> pcm_device_id;
    uint32_t sample_rate = 0;
    uint8_t channels = 0;
    uint8_t bits_per_sample = 0;
    uint64_t bytes_written = 0;
    bool cap_logged = false;
  };

  struct CaptureState {
    ScopedFd dir_fd;
    ControlFlag flag;
    std::unordered_map<uint32_t, CaptureStream> streams;
  };

  struct LoopbackState {
    ControlFlag flag;
    std::deque<int16_t> samples;
    std::optional<uint32_t> playback_stream_id;
    std::optional<uint32_t> capture_stream_id;
    uint32_t sample_rate = 0;
    bool rate_mismatch_logged = false;
    bool non_s16_logged = false;
  };

  struct InjectMeta {
    bool stat_valid = false;
    ino_t ino = 0;
    time_t mtime_sec = 0;
    long mtime_nsec = 0;
    uint64_t file_size = 0;
  };

  struct InjectState {
    std::shared_ptr<const std::vector<uint8_t>> pcm;
    std::unordered_map<uint32_t, size_t> offsets;
  };

  struct PollMeta {
    bool dir_valid = false;
    dev_t dir_dev = 0;
    ino_t dir_ino = 0;
    ControlFlag capture_flag;
    ControlFlag loopback_flag;
    InjectMeta inject_meta;
  };

  static std::optional<OpenedRegularFile> OpenRegularReadAt(int dir_fd,
                                                            const char* name);
  static std::optional<ScopedFd> CreateExclusiveFileAt(int dir_fd,
                                                       const char* name);
  static bool PollControlFile(int dir_fd, const char* name, ControlFlag& flag,
                              bool& restarted);

  void MaybePollConfig();
  void TrimLoopbackSamplesLocked();
  void WriteMetaLocked(uint32_t stream_id, const CaptureStream& stream);

  std::filesystem::path tap_dir_;
  std::chrono::milliseconds active_poll_interval_;
  std::chrono::milliseconds absent_poll_interval_;

  std::atomic<bool> dir_present_{false};
  std::atomic<bool> wants_playback_{false};
  std::atomic<int64_t> next_poll_ns_{0};
  std::atomic<bool> poll_in_progress_{false};

  // Owned exclusively by the single thread that acquires `poll_in_progress_`.
  PollMeta poll_meta_;

  // Separate mutexes so playback file writes never stall capture reads.
  std::mutex capture_mtx_;
  CaptureState capture_;

  std::mutex loopback_mtx_;
  LoopbackState loopback_;
  InjectState inject_;
};

}  // namespace cuttlefish
