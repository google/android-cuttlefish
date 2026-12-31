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

#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/log/log.h"

namespace cuttlefish {
namespace {

constexpr uint64_t kMaxInjectBytes = 8 * 1024 * 1024;
constexpr uint64_t kMaxCaptureBytes = 64ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxLoopbackSamples = 48000 * 2;  // ~2 s @ 48 kHz mono

template <typename Fn>
auto RetryOnEintr(Fn&& fn) -> decltype(fn()) {
  decltype(fn()) rc;
  do {
    rc = fn();
  } while (rc == -1 && errno == EINTR);
  return rc;
}

bool ReadFully(int fd, void* data, size_t byte_count) {
  uint8_t* ptr = static_cast<uint8_t*>(data);
  size_t offset = 0;
  while (offset < byte_count) {
    const ssize_t n = RetryOnEintr([&]() {
      return pread(fd, ptr + offset, byte_count - offset,
                   static_cast<off_t>(offset));
    });
    if (n <= 0) {
      return false;
    }
    offset += static_cast<size_t>(n);
  }
  return true;
}

bool WriteFully(int fd, const void* data, size_t byte_count) {
  const uint8_t* ptr = static_cast<const uint8_t*>(data);
  size_t remaining = byte_count;
  while (remaining > 0) {
    const ssize_t n = RetryOnEintr([&]() { return write(fd, ptr, remaining); });
    if (n <= 0) {
      return false;
    }
    ptr += static_cast<size_t>(n);
    remaining -= static_cast<size_t>(n);
  }
  return true;
}

std::string ReadSmallToken(int fd) {
  char buf[64];
  const ssize_t n =
      RetryOnEintr([&]() { return pread(fd, buf, sizeof(buf), 0); });
  return n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string();
}

int64_t SteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

AudioTap::ScopedFd::~ScopedFd() { reset(); }

void AudioTap::ScopedFd::reset(int new_fd) {
  if (fd_ >= 0) {
    close(fd_);
  }
  fd_ = new_fd;
}

std::optional<AudioTap::OpenedRegularFile> AudioTap::OpenRegularReadAt(
    int dir_fd, const char* name) {
  ScopedFd fd(RetryOnEintr([&]() {
    return openat(dir_fd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  }));
  if (!fd.ok()) {
    return std::nullopt;
  }
  struct stat st{};
  if (fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return std::nullopt;
  }
  return OpenedRegularFile{
      .fd = std::move(fd),
      .size = st.st_size,
      .ino = st.st_ino,
#ifdef __APPLE__
      .mtime_sec = st.st_mtimespec.tv_sec,
      .mtime_nsec = st.st_mtimespec.tv_nsec,
#else
      .mtime_sec = st.st_mtim.tv_sec,
      .mtime_nsec = st.st_mtim.tv_nsec,
#endif
  };
}

std::optional<AudioTap::ScopedFd> AudioTap::CreateExclusiveFileAt(
    int dir_fd, const char* name) {
  // Unlink before O_CREAT|O_EXCL so a pre-existing symlink or hardlink can
  // never be truncated or overwritten.
  unlinkat(dir_fd, name, 0);
  ScopedFd fd(RetryOnEintr([&]() {
    return openat(
        dir_fd, name,
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC,
        0644);
  }));
  if (!fd.ok()) {
    return std::nullopt;
  }
  return fd;
}

bool AudioTap::PollControlFile(int dir_fd, const char* name, ControlFlag& flag,
                               bool& restarted) {
  restarted = false;
  std::optional<OpenedRegularFile> fh = OpenRegularReadAt(dir_fd, name);
  if (!fh) {
    return false;
  }
  std::string new_token = ReadSmallToken(fh->fd.get());
  if (!flag.enabled || fh->ino != flag.ino || new_token != flag.token) {
    restarted = true;
    flag.ino = fh->ino;
    flag.token = std::move(new_token);
  }
  flag.enabled = true;
  return true;
}

AudioTap::AudioTap(std::filesystem::path tap_dir,
                   std::chrono::milliseconds active_poll_interval,
                   std::chrono::milliseconds absent_poll_interval)
    : tap_dir_(std::move(tap_dir)),
      active_poll_interval_(active_poll_interval),
      absent_poll_interval_(absent_poll_interval) {}

bool AudioTap::WantsPlayback() const {
  if (wants_playback_.load(std::memory_order_acquire)) {
    return true;
  }
  return SteadyNowNs() >= next_poll_ns_.load(std::memory_order_relaxed);
}

void AudioTap::TrimLoopbackSamplesLocked() {
  if (loopback_.sample_rate == 0) {
    return;
  }
  // Keep only a short rolling pre-roll window while no capture stream is
  // consuming so live capture starts with ~1.8 s of headroom before hitting
  // kMaxLoopbackSamples.
  const size_t max_samples =
      loopback_.capture_stream_id.has_value()
          ? kMaxLoopbackSamples
          : std::min(kMaxLoopbackSamples,
                     std::max<size_t>(loopback_.sample_rate / 5, 1));
  if (loopback_.samples.size() > max_samples) {
    loopback_.samples.erase(
        loopback_.samples.begin(),
        loopback_.samples.begin() + (loopback_.samples.size() - max_samples));
  }
}

void AudioTap::OnStreamStopped(uint32_t stream_id) {
  if (!dir_present_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(loopback_mtx_);
  if (loopback_.playback_stream_id == stream_id) {
    loopback_.samples.clear();
    loopback_.playback_stream_id.reset();
  }
  if (loopback_.capture_stream_id == stream_id) {
    loopback_.capture_stream_id.reset();
    TrimLoopbackSamplesLocked();
  }
  inject_.offsets.erase(stream_id);
}

void AudioTap::WriteMetaLocked(uint32_t stream_id,
                               const CaptureStream& stream) {
  if (!capture_.dir_fd.ok() || !capture_.flag.enabled) {
    return;
  }
  const std::string meta_name =
      std::format("playback_stream_{}.meta", stream_id);
  const std::string tmp_name =
      std::format("playback_stream_{}.meta.tmp", stream_id);
  std::optional<ScopedFd> fd =
      CreateExclusiveFileAt(capture_.dir_fd.get(), tmp_name.c_str());
  if (!fd) {
    return;
  }
  std::string content = std::format(
      "stream_id={}\nsample_rate={}\nchannels={}\nbits_per_sample={}\n",
      stream_id, stream.sample_rate, static_cast<int>(stream.channels),
      static_cast<int>(stream.bits_per_sample));
  if (stream.pcm_device_id.has_value()) {
    content += std::format("pcm_device_id={}\n", *stream.pcm_device_id);
  }
  const bool ok = WriteFully(fd->get(), content.data(), content.size());
  fd.reset();
  if (!ok || renameat(capture_.dir_fd.get(), tmp_name.c_str(),
                      capture_.dir_fd.get(), meta_name.c_str()) != 0) {
    unlinkat(capture_.dir_fd.get(), tmp_name.c_str(), 0);
  }
}

void AudioTap::MaybePollConfig() {
  const int64_t now_ns = SteadyNowNs();
  if (now_ns < next_poll_ns_.load(std::memory_order_relaxed)) {
    return;
  }
  if (poll_in_progress_.exchange(true, std::memory_order_acquire)) {
    return;
  }
  struct PollGuard {
    std::atomic<bool>& flag;
    ~PollGuard() { flag.store(false, std::memory_order_release); }
  } guard{poll_in_progress_};

  // All filesystem syscalls and inject_mic.pcm reads run outside capture_mtx_
  // and loopback_mtx_ so audio threads never contend on disk I/O.
  ScopedFd fd(RetryOnEintr([&]() {
    return open(tap_dir_.c_str(),
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  }));
  struct stat dir_st{};
  if (!fd.ok() || fstat(fd.get(), &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
    const bool was_valid = poll_meta_.dir_valid;
    poll_meta_ = {};
    wants_playback_.store(false, std::memory_order_release);
    dir_present_.store(false, std::memory_order_release);
    next_poll_ns_.store(
        now_ns + std::chrono::duration_cast<std::chrono::nanoseconds>(
                     absent_poll_interval_)
                     .count(),
        std::memory_order_relaxed);
    if (was_valid) {
      {
        std::lock_guard<std::mutex> lock(capture_mtx_);
        capture_ = {};
      }
      {
        std::lock_guard<std::mutex> lock(loopback_mtx_);
        loopback_ = {};
        inject_ = {};
      }
    }
    return;
  }

  const bool dir_changed = !poll_meta_.dir_valid ||
                           dir_st.st_dev != poll_meta_.dir_dev ||
                           dir_st.st_ino != poll_meta_.dir_ino;
  if (dir_changed) {
    poll_meta_ = {
        .dir_valid = true,
        .dir_dev = dir_st.st_dev,
        .dir_ino = dir_st.st_ino,
    };
  }

  bool capture_restarted = false;
  const bool capture_present = PollControlFile(
      fd.get(), "capture_enable", poll_meta_.capture_flag, capture_restarted);
  const bool capture_disabled =
      !capture_present && poll_meta_.capture_flag.enabled;
  if (!capture_present) {
    poll_meta_.capture_flag = {};
  }

  bool loopback_restarted = false;
  const bool loopback_present =
      PollControlFile(fd.get(), "loopback_enable", poll_meta_.loopback_flag,
                      loopback_restarted);
  const bool loopback_disabled =
      !loopback_present && poll_meta_.loopback_flag.enabled;
  if (!loopback_present) {
    poll_meta_.loopback_flag = {};
  }

  bool inject_updated = false;
  std::shared_ptr<const std::vector<uint8_t>> new_inject_pcm;
  if (std::optional<OpenedRegularFile> fh =
          OpenRegularReadAt(fd.get(), "inject_mic.pcm")) {
    const uint64_t fsize = fh->size > 0 ? static_cast<uint64_t>(fh->size) : 0;
    const bool changed = !poll_meta_.inject_meta.stat_valid ||
                         fh->ino != poll_meta_.inject_meta.ino ||
                         fh->mtime_sec != poll_meta_.inject_meta.mtime_sec ||
                         fh->mtime_nsec != poll_meta_.inject_meta.mtime_nsec ||
                         fsize != poll_meta_.inject_meta.file_size;
    if (changed) {
      inject_updated = true;
      poll_meta_.inject_meta = {
          .stat_valid = true,
          .ino = fh->ino,
          .mtime_sec = fh->mtime_sec,
          .mtime_nsec = fh->mtime_nsec,
          .file_size = fsize,
      };
      if (fsize > kMaxInjectBytes) {
        LOG(WARNING) << "Ignoring oversized audio_tap inject_mic.pcm (" << fsize
                     << " bytes > " << kMaxInjectBytes << ")";
      } else if (fsize > 0) {
        std::shared_ptr<std::vector<uint8_t>> data =
            std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(fsize));
        if (ReadFully(fh->fd.get(), data->data(), data->size())) {
          new_inject_pcm = std::move(data);
        } else {
          LOG(WARNING) << "Failed reading audio_tap inject_mic.pcm";
        }
      }
    }
  } else if (poll_meta_.inject_meta.stat_valid) {
    poll_meta_.inject_meta = {};
    inject_updated = true;
  }

  if (dir_changed || capture_restarted || capture_disabled) {
    std::lock_guard<std::mutex> lock(capture_mtx_);
    if (dir_changed) {
      capture_.streams.clear();
      capture_.dir_fd = std::move(fd);
    }
    if (capture_restarted || capture_disabled) {
      capture_.streams.clear();
    }
    capture_.flag = poll_meta_.capture_flag;
  }

  if (dir_changed || loopback_restarted || loopback_disabled ||
      inject_updated) {
    std::lock_guard<std::mutex> lock(loopback_mtx_);
    if (dir_changed || loopback_restarted || loopback_disabled) {
      loopback_ = {};
      loopback_.flag = poll_meta_.loopback_flag;
    }
    if (dir_changed || inject_updated) {
      inject_.pcm = std::move(new_inject_pcm);
      inject_.offsets.clear();
    }
  }

  wants_playback_.store(capture_present || loopback_present,
                        std::memory_order_release);
  dir_present_.store(true, std::memory_order_release);
  next_poll_ns_.store(
      SteadyNowNs() + std::chrono::duration_cast<std::chrono::nanoseconds>(
                          active_poll_interval_)
                          .count(),
      std::memory_order_relaxed);
}

void AudioTap::OnPlayback(uint32_t stream_id, uint32_t sample_rate,
                          uint8_t channels, uint8_t bits_per_sample,
                          const uint8_t* data, size_t len,
                          std::optional<uint32_t> pcm_device_id) {
  MaybePollConfig();
  if (!wants_playback_.load(std::memory_order_acquire)) {
    return;
  }

  {
    std::lock_guard<std::mutex> lock(capture_mtx_);
    if (capture_.flag.enabled && capture_.dir_fd.ok()) {
      std::unordered_map<uint32_t, CaptureStream>::iterator it =
          capture_.streams.find(stream_id);
      bool opened_now = false;
      if (it == capture_.streams.end() || !it->second.pcm_fd.ok()) {
        const std::string pcm_name =
            std::format("playback_stream_{}.pcm", stream_id);
        if (std::optional<ScopedFd> fd = CreateExclusiveFileAt(
                capture_.dir_fd.get(), pcm_name.c_str())) {
          it = capture_.streams
                   .insert_or_assign(stream_id,
                                     CaptureStream{.pcm_fd = std::move(*fd)})
                   .first;
          opened_now = true;
        }
      }
      if (it != capture_.streams.end() && it->second.pcm_fd.ok()) {
        const uint64_t remaining =
            it->second.bytes_written < kMaxCaptureBytes
                ? kMaxCaptureBytes - it->second.bytes_written
                : 0;
        const size_t to_write =
            static_cast<size_t>(std::min<uint64_t>(len, remaining));
        if (to_write == 0) {
          if (!it->second.cap_logged) {
            LOG(WARNING) << "audio_tap playback capture reached "
                         << kMaxCaptureBytes << " byte cap for stream "
                         << stream_id;
            it->second.cap_logged = true;
          }
        } else if (WriteFully(it->second.pcm_fd.get(), data, to_write)) {
          it->second.bytes_written += to_write;
          const bool format_changed =
              it->second.pcm_device_id != pcm_device_id ||
              it->second.sample_rate != sample_rate ||
              it->second.channels != channels ||
              it->second.bits_per_sample != bits_per_sample;
          it->second.pcm_device_id = pcm_device_id;
          it->second.sample_rate = sample_rate;
          it->second.channels = channels;
          it->second.bits_per_sample = bits_per_sample;
          if (opened_now || format_changed) {
            WriteMetaLocked(stream_id, it->second);
          }
        } else {
          LOG(WARNING) << "Failed writing audio_tap PCM for stream "
                       << stream_id;
          capture_.streams.erase(it);
        }
      }
    }
  }

  {
    std::lock_guard<std::mutex> lock(loopback_mtx_);
    if (loopback_.flag.enabled && channels > 0 && sample_rate > 0) {
      if (bits_per_sample != 16) {
        if (!loopback_.non_s16_logged) {
          LOG(WARNING) << "audio_tap loopback requires 16-bit PCM; ignoring "
                       << static_cast<int>(bits_per_sample) << "-bit playback";
          loopback_.non_s16_logged = true;
        }
        return;
      }
      if (!loopback_.playback_stream_id.has_value()) {
        loopback_.samples.clear();
        loopback_.playback_stream_id = stream_id;
      } else if (*loopback_.playback_stream_id != stream_id) {
        return;
      }
      if (loopback_.sample_rate != sample_rate) {
        loopback_.samples.clear();
        loopback_.sample_rate = sample_rate;
        loopback_.rate_mismatch_logged = false;
      }
      const size_t frame_bytes =
          static_cast<size_t>(channels) * sizeof(int16_t);
      const size_t num_frames = len / frame_bytes;
      for (size_t f = 0; f < num_frames; ++f) {
        int32_t acc = 0;
        for (uint8_t ch = 0; ch < channels; ++ch) {
          int16_t sample = 0;
          std::memcpy(&sample, data + (f * channels + ch) * sizeof(int16_t),
                      sizeof(int16_t));
          acc += sample;
        }
        loopback_.samples.push_back(
            static_cast<int16_t>(acc / static_cast<int32_t>(channels)));
      }
      TrimLoopbackSamplesLocked();
    }
  }
}

bool AudioTap::FillCapture(uint32_t stream_id, uint8_t* dst, size_t len,
                           uint32_t sample_rate, uint8_t channels,
                           uint8_t bits_per_sample) {
  MaybePollConfig();
  if (!dir_present_.load(std::memory_order_acquire)) {
    return false;
  }

  std::lock_guard<std::mutex> lock(loopback_mtx_);
  if (loopback_.flag.enabled) {
    // Only the first active capture stream consumes the mono loopback queue so
    // concurrent capture streams do not steal alternating fragments.
    if (!loopback_.capture_stream_id.has_value()) {
      loopback_.capture_stream_id = stream_id;
    } else if (*loopback_.capture_stream_id != stream_id) {
      return false;
    }
    std::memset(dst, 0, len);
    if (bits_per_sample != 16) {
      if (!loopback_.non_s16_logged) {
        LOG(WARNING) << "audio_tap loopback requires 16-bit PCM; outputting "
                        "silence for "
                     << static_cast<int>(bits_per_sample) << "-bit capture";
        loopback_.non_s16_logged = true;
      }
      return true;
    }
    if (channels == 0 || sample_rate == 0 || loopback_.samples.empty()) {
      return true;
    }
    if (loopback_.sample_rate != sample_rate) {
      if (!loopback_.rate_mismatch_logged) {
        LOG(WARNING) << "audio_tap loopback rate mismatch: playback="
                     << loopback_.sample_rate << " Hz, capture=" << sample_rate
                     << " Hz; outputting silence";
        loopback_.rate_mismatch_logged = true;
      }
      return true;
    }
    const size_t out_frames =
        len / (static_cast<size_t>(channels) * sizeof(int16_t));
    const size_t avail = std::min(out_frames, loopback_.samples.size());
    for (size_t f = 0; f < avail; ++f) {
      const int16_t s = loopback_.samples.front();
      loopback_.samples.pop_front();
      for (uint8_t ch = 0; ch < channels; ++ch) {
        std::memcpy(dst + (f * channels + ch) * sizeof(int16_t), &s,
                    sizeof(int16_t));
      }
    }
    return true;
  }

  if (inject_.pcm && !inject_.pcm->empty()) {
    const std::vector<uint8_t>& pcm = *inject_.pcm;
    const size_t frame_bytes =
        static_cast<size_t>(channels) * (bits_per_sample / 8);
    if (frame_bytes == 0 || pcm.size() < frame_bytes) {
      std::memset(dst, 0, len);
      return true;
    }
    const size_t total = pcm.size() - (pcm.size() % frame_bytes);
    const size_t aligned_len = len - (len % frame_bytes);
    size_t& offset = inject_.offsets[stream_id];
    offset -= (offset % frame_bytes);
    if (offset >= total) {
      offset = 0;
    }
    size_t written = 0;
    while (written < aligned_len) {
      const size_t chunk = std::min(aligned_len - written, total - offset);
      std::memcpy(dst + written, pcm.data() + offset, chunk);
      written += chunk;
      offset = (offset + chunk) % total;
    }
    if (aligned_len < len) {
      std::memset(dst + aligned_len, 0, len - aligned_len);
    }
    return true;
  }
  return false;
}

}  // namespace cuttlefish
