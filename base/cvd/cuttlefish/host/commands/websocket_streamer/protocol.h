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

#include <endian.h>
#include <stddef.h>
#include <stdint.h>

#include <type_traits>

namespace cuttlefish::websocket_streamer {

// Messages exchanged between cvd_websocket_streamer and its client, the
// operator, over a stream socket. This is a cuttlefish specific protocol, not
// based on an existing one. The operator is written in Go, so multi-byte
// fields are big endian instead of native.

// Type of the packets sent to the client
enum class PacketType : uint8_t {
  // A VP8 keyframe of the display. Payload is the VP8 frame.
  kVp8Keyframe = 1,
  // A VP8 delta frame of the display. Payload is the VP8 frame.
  kVp8Delta = 2,
  // The display exists. Payload is DisplayAddedPayload. Sent for every
  // existing display when the client connects, and when a display is added.
  kDisplayAdded = 3,
  // The display was removed. No payload.
  kDisplayRemoved = 4,
};

// Precedes every packet sent to the client.
struct __attribute__((packed)) PacketHeader {
  // Size of the rest of the header and the payload
  uint32_t size;
  PacketType type;
  // Display number. Displays that don't fit in a byte aren't streamed.
  uint8_t display_id;
  // Sequence number of the frame packets, counted per display. 0 for the other
  // packets.
  uint32_t sequence_number;
};
static_assert(sizeof(PacketHeader) == 10);
static_assert(std::is_trivially_copyable_v<PacketHeader>);
static_assert(std::is_standard_layout_v<PacketHeader>);

// Returns the header of a packet with `payload_size` bytes of payload, in the
// byte order sent to the client.
inline PacketHeader MakePacketHeader(PacketType type, uint8_t display_id,
                                     uint32_t sequence_number,
                                     size_t payload_size) {
  return PacketHeader{
      .size = htobe32(static_cast<uint32_t>(
          sizeof(PacketHeader) - sizeof(PacketHeader::size) + payload_size)),
      .type = type,
      .display_id = display_id,
      .sequence_number = htobe32(sequence_number),
  };
}

inline constexpr uint32_t kMaxDisplayNumber = UINT8_MAX;

struct __attribute__((packed)) DisplayAddedPayload {
  uint32_t width;
  uint32_t height;
};
static_assert(sizeof(DisplayAddedPayload) == 8);

enum class CommandType : uint32_t {
  // Start streaming the display. The first frame is a keyframe. No payload.
  kStartDisplay = 1,
  // Stop streaming the display. No payload.
  kStopDisplay = 2,
  // Encode the latest frame of the display again as a keyframe. No payload.
  kRequestKeyframe = 3,
  // Change the target bitrate of the display. Payload is SetBitrateCmd.
  kSetBitrate = 4,
};

struct SetBitrateCmd {
  uint32_t bitrate_kbps;
};

// Target bitrate of a display until the client sets one
inline constexpr uint32_t kDefaultBitrateKbps = 2500;
// Bitrates outside of [kMinBitrateKbps, kMaxBitrateKbps] are ignored
inline constexpr uint32_t kMinBitrateKbps = 100;
inline constexpr uint32_t kMaxBitrateKbps = 20000;

// Sent by the client to the server.
struct Command {
  CommandType type;
  uint32_t display_number;
  union {
    SetBitrateCmd set_bitrate;
  };
};
static_assert(sizeof(Command) == 12);
static_assert(std::is_trivially_copyable_v<Command>);
static_assert(std::is_standard_layout_v<Command>);

}  // namespace cuttlefish::websocket_streamer
