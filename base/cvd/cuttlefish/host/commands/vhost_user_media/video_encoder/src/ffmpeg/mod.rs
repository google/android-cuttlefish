// Copyright 2026, The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

pub mod avcodec;

use anyhow::{Context, anyhow};
use log::{debug, info, warn};
use thiserror::Error;

use crate::controls::{H264Level, H264Profile};
use crate::device::FrameRate;
use crate::format::Nv12M;
use crate::memory::{PlaneMemory, SgListReader};
use avcodec::{
    AVPictureType, AVPixelFormat, AVRational, AvCodec, AvCodecContext, AvError, AvFrame, AvPacket,
    ReceiveResult, SendResult,
};

#[derive(Debug, Error)]
pub enum EncoderError {
    #[error("unsupported configuration: {0}")]
    Unsupported(String),
    #[error("invalid input: {0}")]
    InvalidInput(String),
    #[error("encoder failure: {0}")]
    Failure(#[from] anyhow::Error),
}

pub type EncoderResult<T> = std::result::Result<T, EncoderError>;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EncoderConfig {
    pub input: EncoderInput,
    pub target: EncoderTarget,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EncoderInput {
    pub width: u32,
    pub height: u32,
    pub frame_rate: FrameRate,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EncoderTarget {
    pub bitrate: u32,
    pub h264_profile: H264Profile,
    pub h264_level: H264Level,
    pub gop_size: u32,
}

/// One plane of an NV12 frame.
#[derive(Clone, Copy)]
pub struct Nv12Plane<'a> {
    /// Memory holding the plane.
    pub memory: &'a PlaneMemory,
    /// Start of the pixel data within `memory`.
    pub data_offset: usize,
    /// Distance in bytes between the start of two consecutive lines.
    pub stride: usize,
}

/// An NV12 frame to encode: a Y plane and an interleaved CbCr plane.
#[derive(Clone, Copy)]
pub struct Nv12Frame<'a> {
    pub planes: [Nv12Plane<'a>; 2],
    /// Presentation timestamp of the frame, in microseconds.
    pub timestamp_us: i64,
    /// Request the frame to be encoded as a key frame.
    pub force_keyframe: bool,
}

/// A coded packet produced by the encoder.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct H264Packet {
    /// H.264 Annex-B data, with SPS/PPS in-band ahead of key frames.
    pub data: Vec<u8>,
    /// Timestamp of the input frame this packet was produced from, in microseconds.
    pub timestamp_us: i64,
    /// Whether the packet can be decoded on its own, without earlier packets.
    pub keyframe: bool,
}

/// The libavcodec encoders the device supports.
pub const ENCODERS_SUPPORTED: [&str; 1] = ["libx264"];

/// Timestamps are exchanged with libavcodec in microseconds.
const TIME_BASE: AVRational = AVRational {
    num: 1,
    den: 1_000_000,
};

/// Upper bound on the GOP size handed to libavcodec.
const GOP_SIZE_MAX: i32 = 1 << 16;

pub struct FfmpegEncoder {
    codec: AvCodec,
}

impl FfmpegEncoder {
    pub fn new(encoder: &str) -> EncoderResult<Self> {
        if !ENCODERS_SUPPORTED.contains(&encoder) {
            return Err(EncoderError::Unsupported(format!(
                "encoder {encoder:?} is not supported, expected one of {ENCODERS_SUPPORTED:?}"
            )));
        }
        avcodec::quiet_logging();
        let codec = AvCodec::find_encoder_by_name(encoder).ok_or_else(|| {
            EncoderError::Unsupported(format!("libavcodec has no {encoder} encoder on this host"))
        })?;
        info!("using {} encoder", codec.name());
        Ok(FfmpegEncoder { codec })
    }
}

impl FfmpegEncoder {
    pub fn new_session(&mut self, config: &EncoderConfig) -> EncoderResult<FfmpegEncoderSession> {
        let session = FfmpegEncoderSession::open(self.codec, config)?;
        info!(
            "opened {}x{} {} session",
            config.input.width,
            config.input.height,
            self.codec.name()
        );
        Ok(session)
    }
}

fn x264_profile(profile: H264Profile) -> &'static str {
    match profile {
        H264Profile::Baseline | H264Profile::ConstrainedBaseline => "baseline",
        H264Profile::Main => "main",
        H264Profile::High => "high",
    }
}

fn av_framerate(frame_rate: FrameRate) -> AVRational {
    AVRational {
        num: frame_rate.numerator.max(1) as i32,
        den: frame_rate.denominator.max(1) as i32,
    }
}

pub struct FfmpegEncoderSession {
    codec: AvCodec,
    config: EncoderConfig,
    context: AvCodecContext,
    frame: AvFrame,
    packet: AvPacket,
}

impl FfmpegEncoderSession {
    fn open(codec: AvCodec, config: &EncoderConfig) -> EncoderResult<Self> {
        let context = Self::open_context(&codec, config)?;
        let mut frame = AvFrame::new().context("allocating input frame")?;
        frame
            .alloc_buffer(
                AVPixelFormat::AV_PIX_FMT_NV12,
                config.input.width,
                config.input.height,
            )
            .context("allocating input frame buffer")?;
        let packet = AvPacket::new().context("allocating packet")?;
        Ok(FfmpegEncoderSession {
            codec,
            config: config.clone(),
            context,
            frame,
            packet,
        })
    }

    fn open_context(codec: &AvCodec, config: &EncoderConfig) -> EncoderResult<AvCodecContext> {
        let name = codec.name();
        let mut ctx = AvCodecContext::new(codec).context("allocating codec context")?;
        ctx.set_dimensions(config.input.width, config.input.height);
        ctx.set_pix_fmt(AVPixelFormat::AV_PIX_FMT_NV12);
        ctx.set_time_base(TIME_BASE);
        ctx.set_framerate(av_framerate(config.input.frame_rate));
        ctx.set_bit_rate(config.target.bitrate as i64);
        // V4L2 stateful encoders return frames in order with no reordering delay.
        ctx.set_max_b_frames(0);
        ctx.set_gop_size(if config.target.gop_size == 0 {
            GOP_SIZE_MAX
        } else {
            (config.target.gop_size as i32).min(GOP_SIZE_MAX)
        });
        ctx.set_level(config.target.h264_level.level_idc());

        // x264 options.
        let options = [
            ("preset", "veryfast"),
            ("tune", "zerolatency"),
            ("forced-idr", "1"),
            ("profile", x264_profile(config.target.h264_profile)),
        ];
        for (option, value) in options {
            match ctx.set_private_option(option, value) {
                Ok(()) => (),
                Err(AvError::OPTION_NOT_FOUND) => debug!("{name}: no {option} option"),
                Err(e) => warn!("{name}: could not set {option}={value}: {e}"),
            }
        }

        ctx.open()
            .with_context(|| format!("opening {name} encoder"))?;
        Ok(ctx)
    }

    /// Copies the two NV12 planes of `frame` into `self.frame`, reading them with `reader`.
    fn fill_frame(
        &mut self,
        frame: &Nv12Frame<'_>,
        reader: &dyn SgListReader,
    ) -> EncoderResult<()> {
        self.frame
            .make_writable()
            .map_err(|e| EncoderError::Failure(anyhow!("making input frame writable: {e}")))?;
        let bytes_per_line = Nv12M::bytes_per_line(self.config.input.width) as usize;
        let lines = Nv12M::plane_lines(self.config.input.height);
        for (idx, (plane, lines)) in frame.planes.iter().zip(lines).enumerate() {
            self.frame
                .fill_plane(idx, bytes_per_line, lines as usize, |line, to| {
                    plane
                        .memory
                        .read(reader, plane.data_offset + line * plane.stride, to)
                        .map_err(|errno| {
                            anyhow!(
                                "reading plane {idx}: {}",
                                std::io::Error::from_raw_os_error(errno)
                            )
                        })
                })
                .map_err(EncoderError::Failure)?;
        }
        Ok(())
    }

    /// Collects every packet the encoder has ready.
    fn receive_packets(
        context: &mut AvCodecContext,
        packet: &mut AvPacket,
        packets: &mut Vec<H264Packet>,
    ) -> EncoderResult<ReceiveResult> {
        loop {
            let result = context
                .receive_packet(packet)
                .map_err(|e| EncoderError::Failure(anyhow!("receiving packet: {e}")))?;
            match result {
                ReceiveResult::Received => packets.push(H264Packet {
                    data: packet.data().to_vec(),
                    timestamp_us: packet.pts(),
                    keyframe: packet.is_keyframe(),
                }),
                ReceiveResult::TryAgain | ReceiveResult::Eof => return Ok(result),
            }
        }
    }

    /// Sends `frame` to the encoder, receiving packets whenever it needs room.
    fn send_frame(
        context: &mut AvCodecContext,
        packet: &mut AvPacket,
        frame: &AvFrame,
        packets: &mut Vec<H264Packet>,
    ) -> EncoderResult<()> {
        Self::send(context, packet, Some(frame), packets)
    }

    /// Signals the end of the stream: the encoder then returns its held frames as packets.
    fn send_eof(
        context: &mut AvCodecContext,
        packet: &mut AvPacket,
        packets: &mut Vec<H264Packet>,
    ) -> EncoderResult<()> {
        Self::send(context, packet, None, packets)
    }

    fn send(
        context: &mut AvCodecContext,
        packet: &mut AvPacket,
        frame: Option<&AvFrame>,
        packets: &mut Vec<H264Packet>,
    ) -> EncoderResult<()> {
        loop {
            let sent = context
                .send_frame(frame)
                .map_err(|e| EncoderError::Failure(anyhow!("sending frame: {e}")))?;
            match sent {
                SendResult::Sent => return Ok(()),
                SendResult::TryAgain => {
                    if Self::receive_packets(context, packet, packets)? == ReceiveResult::Eof {
                        return Err(EncoderError::Failure(anyhow!(
                            "encoder refused a frame after end of stream"
                        )));
                    }
                }
            }
        }
    }
}

impl FfmpegEncoderSession {
    /// Encodes `frame`, reading its planes with `reader`.
    ///
    /// The frame is consumed synchronously: the caller may reuse its memory as soon as this
    /// returns. Returns the packets that are complete so far.
    pub fn encode(
        &mut self,
        frame: Nv12Frame<'_>,
        reader: &dyn SgListReader,
    ) -> EncoderResult<Vec<H264Packet>> {
        self.fill_frame(&frame, reader)?;
        self.frame.set_pts(frame.timestamp_us);
        self.frame.set_pict_type(if frame.force_keyframe {
            AVPictureType::AV_PICTURE_TYPE_I
        } else {
            AVPictureType::AV_PICTURE_TYPE_NONE
        });

        let mut packets = Vec::new();
        Self::send_frame(
            &mut self.context,
            &mut self.packet,
            &self.frame,
            &mut packets,
        )?;
        Self::receive_packets(&mut self.context, &mut self.packet, &mut packets)?;
        Ok(packets)
    }

    /// Encodes all frames still held by the encoder and returns their packets. Afterwards
    /// the session accepts new frames again, the first one being a key frame.
    pub fn flush(&mut self) -> EncoderResult<Vec<H264Packet>> {
        let mut packets = Vec::new();
        Self::send_eof(&mut self.context, &mut self.packet, &mut packets)?;
        if Self::receive_packets(&mut self.context, &mut self.packet, &mut packets)?
            != ReceiveResult::Eof
        {
            warn!("{}: drain did not reach end of stream", self.codec.name());
        }
        // A drained context accepts no more frames, so replace it with a fresh one.
        // `avcodec_flush_buffers` would reuse it but is only supported by encoders with
        // `AV_CODEC_CAP_ENCODER_FLUSH`.
        self.context = Self::open_context(&self.codec, &self.config)?;
        Ok(packets)
    }

    pub fn set_bitrate(&mut self, bitrate: u32) -> EncoderResult<()> {
        self.config.target.bitrate = bitrate;
        self.context.set_bit_rate(bitrate as i64);
        Ok(())
    }

    pub fn set_frame_rate(&mut self, frame_rate: FrameRate) -> EncoderResult<()> {
        self.config.input.frame_rate = frame_rate;
        self.context.set_framerate(av_framerate(frame_rate));
        Ok(())
    }
}
