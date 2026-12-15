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

//! V4L2 stateful encoder device.
//!
//! Implements the memory-to-memory stateful encoder interface
//! (<https://docs.kernel.org/userspace-api/media/v4l/dev-encoder.html>).
//!
//! The two queues are named from the guest's point of view:
//!
//! * `OUTPUT`: raw frames, guest → device.
//! * `CAPTURE`: encoded packets, device → guest.

use std::collections::VecDeque;
use std::io::Result as IoResult;
use std::os::fd::BorrowedFd;

use log::{debug, error, info, warn};
use v4l2r::bindings;
use v4l2r::ioctl::{
    BufferCapabilities, BufferField, BufferFlags, CtrlId, CtrlWhich, EventType, QueryCtrlFlags,
    SubscribeEventFlags, V4l2Buffer, V4l2PlanesWithBacking, V4l2PlanesWithBackingMut,
};
use v4l2r::memory::MemoryType;
use v4l2r::{QueueDirection, QueueType};
use virtio_media::io::{ReadFromDescriptorChain, WriteToDescriptorChain};
use virtio_media::ioctl::{IoctlResult, VirtioMediaIoctlHandler, virtio_media_dispatch_ioctl};
use virtio_media::protocol::{DequeueBufferEvent, SessionEvent, SgEntry, V4l2Event, V4l2Ioctl};
use virtio_media::{VirtioMediaDevice, VirtioMediaDeviceSession, VirtioMediaEventQueue};

use crate::controls::EncoderControls;
use crate::ffmpeg::{
    EncoderConfig, EncoderInput, EncoderTarget, FfmpegEncoder, FfmpegEncoderSession, H264Packet,
    Nv12Frame, Nv12Plane,
};
use crate::format::{H264, Nv12M};
use crate::memory::{PlaneMemory, SgListReader, SgListWriter};

/// Range of valid frame dimension (width or height, independently).
pub const FRAME_DIMENSION_MIN: u32 = 16;
pub const FRAME_DIMENSION_MAX: u32 = 4096;
const FRAME_DIMENSION_STEP: u32 = 2;

/// Default frame size before the guest sets one.
const FRAME_WIDTH_DEFAULT: u32 = 640;
const FRAME_HEIGHT_DEFAULT: u32 = 480;

/// Most buffers a queue can hold.
const QUEUE_BUFFERS_MAX: u32 = 32;

/// Frame rate as a fraction of frames per second.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FrameRate {
    pub numerator: u32,
    pub denominator: u32,
}

impl Default for FrameRate {
    fn default() -> Self {
        FrameRate {
            numerator: 30,
            denominator: 1,
        }
    }
}

pub fn device_caps() -> u32 {
    (v4l2r::ioctl::Capabilities::VIDEO_M2M_MPLANE | v4l2r::ioctl::Capabilities::STREAMING).bits()
}

fn timeval_to_us(tv: bindings::timeval) -> i64 {
    (tv.tv_sec as i64) * 1_000_000 + tv.tv_usec as i64
}

fn us_to_timeval(us: i64) -> bindings::timeval {
    bindings::timeval {
        tv_sec: us.div_euclid(1_000_000) as bindings::__time_t,
        tv_usec: us.rem_euclid(1_000_000) as bindings::__suseconds_t,
    }
}

/// Rounds `value` to the closest accepted dimension.
fn clamp_dimension(value: u32) -> u32 {
    let value = value.clamp(FRAME_DIMENSION_MIN, FRAME_DIMENSION_MAX);
    value - value % FRAME_DIMENSION_STEP
}

/// Returns the raw `V4L2_CID_*` value of `id`.
fn ctrl_id(id: CtrlId) -> u32 {
    // SAFETY: `CtrlId` is a tuple struct wrapping a single `u32` and v4l2r 0.0.6 exposes no
    // accessor for it.
    unsafe { std::mem::transmute(id) }
}

struct Buffer {
    /// V4L2 representation reported to the guest on `QUERYBUF`/`DQBUF`.
    v4l2_buffer: V4l2Buffer,
    /// Memory of each V4L2 plane.
    planes: Vec<PlaneMemory>,
    queued: bool,
}

impl Buffer {
    fn new(queue: QueueType, index: u32, plane_sizes: &[u32]) -> Self {
        let planes: Vec<PlaneMemory> = plane_sizes
            .iter()
            .map(|_| PlaneMemory {
                sg_list: Vec::new(),
            })
            .collect();
        let mut v4l2_buffer = V4l2Buffer::new(queue, index, MemoryType::UserPtr);
        // TODO(b/520129053): `set_num_planes()` cannot size up, set the plane count directly.
        // SAFETY: `length` is the plane count of a multi-planar `v4l2_buffer`, and the backing
        // planes array of `V4l2Buffer` always has `VIDEO_MAX_PLANES` entries.
        unsafe {
            (*v4l2_buffer.as_mut_ptr()).length = planes.len() as u32;
        }
        for (plane, &size) in v4l2_buffer.planes_iter_mut().zip(plane_sizes) {
            *plane.length = size;
        }
        v4l2_buffer.set_field(BufferField::None);
        v4l2_buffer.set_flags(BufferFlags::TIMESTAMP_COPY);
        Buffer {
            v4l2_buffer,
            planes,
            queued: false,
        }
    }

    fn set_queued(&mut self, queued: bool) {
        self.queued = queued;
        if queued {
            self.v4l2_buffer.add_flags(BufferFlags::QUEUED);
            self.v4l2_buffer.clear_flags(
                BufferFlags::ERROR
                    | BufferFlags::LAST
                    | BufferFlags::KEYFRAME
                    | BufferFlags::PFRAME,
            );
        } else {
            self.v4l2_buffer.clear_flags(BufferFlags::QUEUED);
        }
    }
}

#[derive(Default)]
struct Queue {
    buffers: Vec<Buffer>,
    streaming: bool,
    sequence: u32,
}

impl Queue {
    fn buffer_mut(&mut self, index: u32) -> IoctlResult<&mut Buffer> {
        self.buffers.get_mut(index as usize).ok_or(libc::EINVAL)
    }
}

/// An item waiting for a `CAPTURE` buffer.
enum PendingCapture {
    Packet(H264Packet),
    /// Last packet of a drain, carries `V4L2_BUF_FLAG_LAST`.
    LastPacket(H264Packet),
    /// Empty buffer carrying `V4L2_BUF_FLAG_LAST`, for a drain that produced no packet.
    Eos,
}

/// Session data of [`VideoEncoderDevice`].
pub struct VideoEncoderSession {
    id: u32,
    /// `OUTPUT` queue: raw frames from the guest.
    output: Queue,
    /// `CAPTURE` queue: coded packets to the guest.
    capture: Queue,
    width: u32,
    height: u32,
    frame_rate: FrameRate,
    controls: EncoderControls,
    encoder_session: Option<FfmpegEncoderSession>,
    /// `OUTPUT` buffers queued while the encoder is not running.
    pending_input: VecDeque<u32>,
    /// `CAPTURE` buffers queued by the guest and not filled yet.
    pending_capture: VecDeque<u32>,
    /// Packets encoded and not delivered yet.
    pending_packets: VecDeque<PendingCapture>,
    /// Set by `ENCODER_CMD STOP` until `START`: input is held back.
    stopped: bool,
    eos_subscribed: bool,
}

impl VirtioMediaDeviceSession for VideoEncoderSession {
    fn poll_fd(&self) -> Option<BorrowedFd<'_>> {
        None
    }
}

impl VideoEncoderSession {
    fn queue(&self, queue: QueueType) -> IoctlResult<&Queue> {
        match queue {
            QueueType::VideoOutputMplane => Ok(&self.output),
            QueueType::VideoCaptureMplane => Ok(&self.capture),
            _ => Err(libc::EINVAL),
        }
    }

    fn queue_mut(&mut self, queue: QueueType) -> IoctlResult<&mut Queue> {
        match queue {
            QueueType::VideoOutputMplane => Ok(&mut self.output),
            QueueType::VideoCaptureMplane => Ok(&mut self.capture),
            _ => Err(libc::EINVAL),
        }
    }

    /// Whether frames can be encoded right now.
    fn is_running(&self) -> bool {
        self.output.streaming && self.capture.streaming && !self.stopped
    }

    fn encoder_config(&self) -> EncoderConfig {
        EncoderConfig {
            input: EncoderInput {
                width: self.width,
                height: self.height,
                frame_rate: self.frame_rate,
            },
            target: EncoderTarget {
                bitrate: self.controls.bitrate as u32,
                h264_profile: self.controls.h264_profile(),
                h264_level: self.controls.h264_level(),
                gop_size: self.controls.gop_size as u32,
            },
        }
    }

    fn update_bitrate(&mut self) {
        let bitrate = self.controls.bitrate as u32;
        if let Some(encoder_session) = self.encoder_session.as_mut() {
            if let Err(e) = encoder_session.set_bitrate(bitrate) {
                warn!("session {}: cannot change bitrate: {e}", self.id);
            }
        }
    }

    fn plane_sizes(&self, queue: QueueType) -> Vec<u32> {
        match queue.direction() {
            QueueDirection::Output => Nv12M::plane_sizes(self.width, self.height).to_vec(),
            QueueDirection::Capture => vec![H264::buffer_size(self.width, self.height)],
        }
    }

    fn format(&self, queue: QueueType) -> bindings::v4l2_format {
        format_for(queue, self.width, self.height)
    }
}

/// Rounds the frame size requested in `format` into the dimensions the encoder accepts.
///
/// V4L2 lets a device adjust a requested format to the closest one it supports instead of
/// rejecting it. Only the `OUTPUT` queue sets the size; for the `CAPTURE` queue the current
/// size is returned unchanged.
fn supported_size(
    session: &VideoEncoderSession,
    queue: QueueType,
    format: bindings::v4l2_format,
) -> (u32, u32) {
    // SAFETY: `fmt` is a union; `pix_mp` is its active member because `queue`, derived from
    // `format.type_` by the ioctl dispatcher, is multi-planar.
    let pix_mp = unsafe { format.fmt.pix_mp };
    if queue.direction() == QueueDirection::Output && pix_mp.width != 0 && pix_mp.height != 0 {
        (
            clamp_dimension(pix_mp.width),
            clamp_dimension(pix_mp.height),
        )
    } else {
        (session.width, session.height)
    }
}

fn format_for(queue: QueueType, width: u32, height: u32) -> bindings::v4l2_format {
    let mut pix_mp = bindings::v4l2_pix_format_mplane {
        width,
        height,
        field: bindings::v4l2_field_V4L2_FIELD_NONE,
        colorspace: bindings::v4l2_colorspace_V4L2_COLORSPACE_REC709,
        ..Default::default()
    };
    match queue.direction() {
        QueueDirection::Output => {
            pix_mp.pixelformat = Nv12M::PIXEL_FORMAT.into();
            let sizes = Nv12M::plane_sizes(width, height);
            pix_mp.num_planes = sizes.len() as u8;
            for (dst, size) in pix_mp.plane_fmt.iter_mut().zip(sizes) {
                dst.bytesperline = Nv12M::bytes_per_line(width);
                dst.sizeimage = size;
            }
        }
        QueueDirection::Capture => {
            pix_mp.pixelformat = H264::PIXEL_FORMAT.into();
            pix_mp.num_planes = 1;
            pix_mp.plane_fmt[0].sizeimage = H264::buffer_size(width, height);
        }
    }
    bindings::v4l2_format {
        type_: queue as u32,
        fmt: bindings::v4l2_format__bindgen_ty_1 { pix_mp },
    }
}

/// Video encoder exposed to the guest as a V4L2 encoder.
///
/// `Q` delivers events to the guest and `G` reads and writes the guest memory backing the
/// `USERPTR` buffers.
pub struct VideoEncoderDevice<Q, G>
where
    Q: VirtioMediaEventQueue,
    G: SgListReader + SgListWriter,
{
    ffmpeg_encoder: FfmpegEncoder,
    event_queue: Q,
    guest_mem: G,
}

impl<Q, G> VideoEncoderDevice<Q, G>
where
    Q: VirtioMediaEventQueue,
    G: SgListReader + SgListWriter,
{
    pub fn new(ffmpeg_encoder: FfmpegEncoder, event_queue: Q, guest_mem: G) -> Self {
        VideoEncoderDevice {
            ffmpeg_encoder,
            event_queue,
            guest_mem,
        }
    }

    fn send_dqbuf(&mut self, session_id: u32, buffer: &V4l2Buffer) {
        self.event_queue
            .send_event(V4l2Event::DequeueBuffer(DequeueBufferEvent::new(
                session_id,
                buffer.clone(),
            )));
    }

    fn send_eos(&mut self, session: &VideoEncoderSession) {
        if !session.eos_subscribed {
            return;
        }
        self.event_queue
            .send_event(V4l2Event::Event(SessionEvent::new(
                session.id,
                bindings::v4l2_event {
                    type_: bindings::V4L2_EVENT_EOS,
                    ..Default::default()
                },
            )));
    }

    fn alloc_buffers(session: &mut VideoEncoderSession, queue_type: QueueType, count: u32) {
        let plane_sizes = session.plane_sizes(queue_type);
        let buffers = (0..count)
            .map(|index| Buffer::new(queue_type, index, &plane_sizes))
            .collect();
        // `queue_type` was validated by the caller.
        if let Ok(queue) = session.queue_mut(queue_type) {
            queue.buffers = buffers;
        }
    }

    fn open_encoder_session(&mut self, session: &mut VideoEncoderSession) -> IoctlResult<()> {
        let config = session.encoder_config();
        info!("session {}: starting encoder {:?}", session.id, config);
        let encoder_session = self.ffmpeg_encoder.new_session(&config).map_err(|e| {
            error!("session {}: cannot start encoder: {e}", session.id);
            libc::EIO
        })?;
        session.encoder_session = Some(encoder_session);
        Ok(())
    }

    fn reset_encoding(&mut self, session: &mut VideoEncoderSession) {
        session.encoder_session = None;
        session.pending_packets.clear();
        session.stopped = false;
    }

    fn encode_buffer(&mut self, session: &mut VideoEncoderSession, index: u32) -> IoctlResult<()> {
        let session_id = session.id;
        let force_keyframe = session.controls.take_force_keyframe();
        let plane_sizes = Nv12M::plane_sizes(session.width, session.height);
        let stride = Nv12M::bytes_per_line(session.width) as usize;
        let encoder_session = session.encoder_session.as_mut();

        let buffer = session.output.buffer_mut(index)?;
        let timestamp_us = timeval_to_us(buffer.v4l2_buffer.timestamp());

        let mut planes = Vec::with_capacity(buffer.planes.len());
        let mut size_error = None;
        for (i, (v4l2_plane, memory)) in buffer
            .v4l2_buffer
            .planes_iter()
            .zip(&buffer.planes)
            .enumerate()
        {
            let data_offset = v4l2_plane.data_offset.copied().unwrap_or(0) as usize;
            let size = plane_sizes.get(i).map_or(0, |&size| size as usize);
            if memory.len() < data_offset + size {
                error!(
                    "session {session_id}: buffer {index} plane {i} holds {} bytes, {} needed",
                    memory.len(),
                    data_offset + size
                );
                size_error = Some(libc::EINVAL);
                break;
            }
            planes.push(Nv12Plane {
                memory,
                data_offset,
                stride,
            });
        }

        let result = match (size_error, planes.as_slice()) {
            (Some(e), _) => Err(e),
            (None, &[y, uv]) => {
                let encoder_session = encoder_session.ok_or(libc::EIO)?;
                encoder_session
                    .encode(
                        Nv12Frame {
                            planes: [y, uv],
                            timestamp_us,
                            force_keyframe,
                        },
                        &self.guest_mem,
                    )
                    .map_err(|e| {
                        error!("session {session_id}: encoding buffer {index}: {e}");
                        libc::EIO
                    })
            }
            (None, planes) => {
                error!(
                    "session {session_id}: buffer {index} has {} planes, {} expected",
                    planes.len(),
                    Nv12M::NUM_PLANES
                );
                Err(libc::EINVAL)
            }
        };

        let sequence = session.output.sequence;
        session.output.sequence = sequence.wrapping_add(1);
        let buffer = session.output.buffer_mut(index)?;
        buffer.set_queued(false);
        buffer.v4l2_buffer.set_sequence(sequence);
        match result {
            Ok(packets) => {
                session
                    .pending_packets
                    .extend(packets.into_iter().map(PendingCapture::Packet));
            }
            Err(_) => buffer.v4l2_buffer.add_flags(BufferFlags::ERROR),
        }
        let v4l2_buffer = buffer.v4l2_buffer.clone();
        self.send_dqbuf(session.id, &v4l2_buffer);

        self.deliver_packets(session);
        Ok(())
    }

    fn process_pending_input(&mut self, session: &mut VideoEncoderSession) -> IoctlResult<()> {
        if session.is_running() && session.encoder_session.is_none() {
            self.open_encoder_session(session)?;
        }
        while session.is_running() {
            let Some(index) = session.pending_input.pop_front() else {
                break;
            };
            self.encode_buffer(session, index)?;
        }
        Ok(())
    }

    fn deliver_packets(&mut self, session: &mut VideoEncoderSession) {
        while !session.pending_packets.is_empty() && !session.pending_capture.is_empty() {
            let Some(index) = session.pending_capture.pop_front() else {
                break;
            };
            let Some(pending) = session.pending_packets.pop_front() else {
                break;
            };
            let sequence = session.capture.sequence;
            session.capture.sequence = sequence.wrapping_add(1);
            let Ok(buffer) = session.capture.buffer_mut(index) else {
                continue;
            };
            buffer.set_queued(false);
            let mut flags = BufferFlags::TIMESTAMP_COPY;
            let mut bytes_used = 0;
            let (packet, last) = match &pending {
                PendingCapture::Packet(packet) => (Some(packet), false),
                PendingCapture::LastPacket(packet) => (Some(packet), true),
                PendingCapture::Eos => (None, true),
            };
            if let Some(packet) = packet {
                match buffer.planes[0].write(&self.guest_mem, &packet.data) {
                    Ok(()) => bytes_used = packet.data.len() as u32,
                    Err(_) => {
                        error!(
                            "session {}: packet of {} bytes does not fit CAPTURE buffer {index}",
                            session.id,
                            packet.data.len()
                        );
                        flags |= BufferFlags::ERROR;
                    }
                }
                flags |= if packet.keyframe {
                    BufferFlags::KEYFRAME
                } else {
                    BufferFlags::PFRAME
                };
                buffer
                    .v4l2_buffer
                    .set_timestamp(us_to_timeval(packet.timestamp_us));
            }
            if last {
                flags |= BufferFlags::LAST;
            }
            *buffer.v4l2_buffer.get_first_plane_mut().bytesused = bytes_used;
            buffer.v4l2_buffer.set_flags(flags);
            buffer.v4l2_buffer.set_sequence(sequence);
            let v4l2_buffer = buffer.v4l2_buffer.clone();
            self.send_dqbuf(session.id, &v4l2_buffer);
        }
    }

    /// `ENCODER_CMD STOP`: drains the encoder and queues the terminating packet.
    fn drain(&mut self, session: &mut VideoEncoderSession) -> IoctlResult<()> {
        if session.stopped {
            // A drain is already in progress or completed; nothing more to do.
            return Ok(());
        }
        if !(session.output.streaming && session.capture.streaming) {
            // Nothing is in flight; the command is accepted without effect.
            return Ok(());
        }
        session.stopped = true;
        let packets = match session.encoder_session.as_mut() {
            Some(encoder_session) => encoder_session.flush().map_err(|e| {
                error!("session {}: draining encoder: {e}", session.id);
                libc::EIO
            })?,
            None => Vec::new(),
        };
        session
            .pending_packets
            .extend(packets.into_iter().map(PendingCapture::Packet));
        match session.pending_packets.pop_back() {
            Some(PendingCapture::Packet(packet)) => session
                .pending_packets
                .push_back(PendingCapture::LastPacket(packet)),
            Some(pending) => session.pending_packets.push_back(pending),
            None => session.pending_packets.push_back(PendingCapture::Eos),
        }
        self.send_eos(session);
        self.deliver_packets(session);
        Ok(())
    }
}

impl<Q, G, Reader, Writer> VirtioMediaDevice<Reader, Writer> for VideoEncoderDevice<Q, G>
where
    Q: VirtioMediaEventQueue,
    G: SgListReader + SgListWriter,
    Reader: ReadFromDescriptorChain,
    Writer: WriteToDescriptorChain,
{
    type Session = VideoEncoderSession;

    fn new_session(&mut self, session_id: u32) -> Result<Self::Session, i32> {
        debug!("session {session_id}: opened");
        Ok(VideoEncoderSession {
            id: session_id,
            output: Queue::default(),
            capture: Queue::default(),
            width: FRAME_WIDTH_DEFAULT,
            height: FRAME_HEIGHT_DEFAULT,
            frame_rate: FrameRate::default(),
            controls: EncoderControls::default(),
            encoder_session: None,
            pending_input: VecDeque::new(),
            pending_capture: VecDeque::new(),
            pending_packets: VecDeque::new(),
            stopped: false,
            eos_subscribed: false,
        })
    }

    fn close_session(&mut self, mut session: Self::Session) {
        debug!("session {}: closed", session.id);
        self.reset_encoding(&mut session);
    }

    fn do_ioctl(
        &mut self,
        session: &mut Self::Session,
        ioctl: V4l2Ioctl,
        reader: &mut Reader,
        writer: &mut Writer,
    ) -> IoResult<()> {
        virtio_media_dispatch_ioctl(self, session, ioctl, reader, writer)
    }

    fn do_mmap(
        &mut self,
        _session: &mut Self::Session,
        _flags: u32,
        _offset: u32,
    ) -> Result<(u64, u64), i32> {
        // Only `V4L2_MEMORY_USERPTR` buffers are supported.
        Err(libc::EINVAL)
    }

    fn do_munmap(&mut self, _guest_addr: u64) -> Result<(), i32> {
        Err(libc::EINVAL)
    }
}

impl<Q, G> VirtioMediaIoctlHandler for VideoEncoderDevice<Q, G>
where
    Q: VirtioMediaEventQueue,
    G: SgListReader + SgListWriter,
{
    type Session = VideoEncoderSession;

    fn enum_fmt(
        &mut self,
        _session: &Self::Session,
        queue: QueueType,
        index: u32,
    ) -> IoctlResult<bindings::v4l2_fmtdesc> {
        if index != 0 {
            return Err(libc::EINVAL);
        }
        let (pixelformat, description, flags) = match queue {
            QueueType::VideoOutputMplane => (Nv12M::PIXEL_FORMAT, Nv12M::DESCRIPTION, 0),
            QueueType::VideoCaptureMplane => (
                H264::PIXEL_FORMAT,
                H264::DESCRIPTION,
                bindings::V4L2_FMT_FLAG_COMPRESSED,
            ),
            _ => return Err(libc::EINVAL),
        };
        let mut desc = bindings::v4l2_fmtdesc {
            index,
            type_: queue as u32,
            flags,
            pixelformat: pixelformat.into(),
            ..Default::default()
        };
        let len = description.len().min(desc.description.len() - 1);
        for (dst, src) in desc
            .description
            .iter_mut()
            .zip(&description.as_bytes()[..len])
        {
            *dst = *src as _;
        }
        Ok(desc)
    }

    fn enum_framesizes(
        &mut self,
        _session: &Self::Session,
        index: u32,
        pixel_format: u32,
    ) -> IoctlResult<bindings::v4l2_frmsizeenum> {
        let known = pixel_format == u32::from(Nv12M::PIXEL_FORMAT)
            || pixel_format == u32::from(H264::PIXEL_FORMAT);
        if !known || index != 0 {
            return Err(libc::EINVAL);
        }
        Ok(bindings::v4l2_frmsizeenum {
            index,
            pixel_format,
            type_: bindings::v4l2_frmsizetypes_V4L2_FRMSIZE_TYPE_STEPWISE,
            __bindgen_anon_1: bindings::v4l2_frmsizeenum__bindgen_ty_1 {
                stepwise: bindings::v4l2_frmsize_stepwise {
                    min_width: FRAME_DIMENSION_MIN,
                    max_width: FRAME_DIMENSION_MAX,
                    step_width: FRAME_DIMENSION_STEP,
                    min_height: FRAME_DIMENSION_MIN,
                    max_height: FRAME_DIMENSION_MAX,
                    step_height: FRAME_DIMENSION_STEP,
                },
            },
            ..Default::default()
        })
    }

    fn g_fmt(
        &mut self,
        session: &Self::Session,
        queue: QueueType,
    ) -> IoctlResult<bindings::v4l2_format> {
        session.queue(queue)?;
        Ok(session.format(queue))
    }

    fn try_fmt(
        &mut self,
        session: &Self::Session,
        queue: QueueType,
        format: bindings::v4l2_format,
    ) -> IoctlResult<bindings::v4l2_format> {
        session.queue(queue)?;
        let (width, height) = supported_size(session, queue, format);
        Ok(format_for(queue, width, height))
    }

    fn s_fmt(
        &mut self,
        session: &mut Self::Session,
        queue: QueueType,
        format: bindings::v4l2_format,
    ) -> IoctlResult<bindings::v4l2_format> {
        if !session.queue(queue)?.buffers.is_empty() {
            return Err(libc::EBUSY);
        }
        let (new_width, new_height) = supported_size(session, queue, format);
        // Changing the frame size while CAPTURE buffers are allocated is an error, they are
        // sized for the current one.
        if (new_width, new_height) != (session.width, session.height)
            && !session.capture.buffers.is_empty()
        {
            return Err(libc::EBUSY);
        }
        session.width = new_width;
        session.height = new_height;
        info!(
            "session {}: {:?} format set, {}x{}",
            session.id, queue, session.width, session.height
        );
        Ok(session.format(queue))
    }

    fn g_parm(
        &mut self,
        session: &Self::Session,
        queue: QueueType,
    ) -> IoctlResult<bindings::v4l2_streamparm> {
        session.queue(queue)?;
        let mut parm = bindings::v4l2_streamparm {
            type_: queue as u32,
            ..Default::default()
        };
        let timeperframe = bindings::v4l2_fract {
            numerator: session.frame_rate.denominator,
            denominator: session.frame_rate.numerator,
        };
        match queue.direction() {
            QueueDirection::Output => {
                parm.parm.output.capability = bindings::V4L2_CAP_TIMEPERFRAME;
                parm.parm.output.timeperframe = timeperframe;
            }
            QueueDirection::Capture => {
                parm.parm.capture.capability = bindings::V4L2_CAP_TIMEPERFRAME;
                parm.parm.capture.timeperframe = timeperframe;
            }
        }
        Ok(parm)
    }

    fn s_parm(
        &mut self,
        session: &mut Self::Session,
        parm: bindings::v4l2_streamparm,
    ) -> IoctlResult<bindings::v4l2_streamparm> {
        // The frame rate is a property of the OUTPUT queue; the CAPTURE queue mirrors it.
        if parm.type_ == QueueType::VideoOutputMplane as u32 {
            // SAFETY: `output` is the union member for the OUTPUT queue.
            let timeperframe = unsafe { parm.parm.output.timeperframe };
            if timeperframe.numerator != 0 && timeperframe.denominator != 0 {
                session.frame_rate = FrameRate {
                    numerator: timeperframe.denominator,
                    denominator: timeperframe.numerator,
                };
                if let Some(encoder_session) = session.encoder_session.as_mut() {
                    if let Err(e) = encoder_session.set_frame_rate(session.frame_rate) {
                        warn!("session {}: cannot change frame rate: {e}", session.id);
                    }
                }
            }
        } else if parm.type_ != QueueType::VideoCaptureMplane as u32 {
            return Err(libc::EINVAL);
        }
        let queue = QueueType::n(parm.type_).ok_or(libc::EINVAL)?;
        self.g_parm(session, queue)
    }

    fn reqbufs(
        &mut self,
        session: &mut Self::Session,
        queue_type: QueueType,
        memory: MemoryType,
        count: u32,
    ) -> IoctlResult<bindings::v4l2_requestbuffers> {
        if memory != MemoryType::UserPtr {
            return Err(libc::EINVAL);
        }
        if session.queue(queue_type)?.streaming {
            return Err(libc::EBUSY);
        }
        if session.queue(queue_type)?.buffers.iter().any(|b| b.queued) {
            self.streamoff(session, queue_type)?;
        }
        let count = count.min(QUEUE_BUFFERS_MAX);
        Self::alloc_buffers(session, queue_type, count);
        Ok(bindings::v4l2_requestbuffers {
            count,
            type_: queue_type as u32,
            memory: memory as u32,
            capabilities: (BufferCapabilities::SUPPORTS_USERPTR
                | BufferCapabilities::SUPPORTS_ORPHANED_BUFS)
                .bits(),
            ..Default::default()
        })
    }

    fn querybuf(
        &mut self,
        session: &Self::Session,
        queue: QueueType,
        index: u32,
    ) -> IoctlResult<V4l2Buffer> {
        session
            .queue(queue)?
            .buffers
            .get(index as usize)
            .map(|b| b.v4l2_buffer.clone())
            .ok_or(libc::EINVAL)
    }

    fn qbuf(
        &mut self,
        session: &mut Self::Session,
        buffer: V4l2Buffer,
        guest_regions: Vec<Vec<SgEntry>>,
    ) -> IoctlResult<V4l2Buffer> {
        let queue_type = buffer.queue();
        let index = buffer.index();
        let queue = session.queue_mut(queue_type)?;
        if buffer.memory() != MemoryType::UserPtr {
            return Err(libc::EINVAL);
        }
        let host_buffer = queue.buffer_mut(index)?;
        if host_buffer.queued {
            return Err(libc::EINVAL);
        }
        if buffer.num_planes() != host_buffer.planes.len()
            || guest_regions.len() != host_buffer.planes.len()
        {
            error!(
                "qbuf: {} planes with {} region lists, {} expected",
                buffer.num_planes(),
                guest_regions.len(),
                host_buffer.planes.len()
            );
            return Err(libc::EINVAL);
        }

        host_buffer.v4l2_buffer.set_timestamp(buffer.timestamp());
        host_buffer.v4l2_buffer.set_field(BufferField::None);
        for (host_plane, guest_plane) in host_buffer
            .v4l2_buffer
            .planes_iter_mut()
            .zip(buffer.planes_iter())
        {
            *host_plane.bytesused = *guest_plane.bytesused;
            *host_plane.length = *guest_plane.length;
            if let Some(data_offset) = host_plane.data_offset {
                *data_offset = guest_plane.data_offset.copied().unwrap_or(0);
            }
        }
        if let (
            V4l2PlanesWithBacking::UserPtr(guest_planes),
            V4l2PlanesWithBackingMut::UserPtr(host_planes),
        ) = (
            buffer.planes_with_backing_iter(),
            host_buffer.v4l2_buffer.planes_with_backing_iter_mut(),
        ) {
            for (guest_plane, mut host_plane) in guest_planes.zip(host_planes) {
                host_plane.set_userptr(guest_plane.userptr());
            }
        }
        for (plane, sg_list) in host_buffer.planes.iter_mut().zip(guest_regions) {
            plane.sg_list = sg_list;
        }
        host_buffer.set_queued(true);
        let response = host_buffer.v4l2_buffer.clone();

        match queue_type.direction() {
            QueueDirection::Output => {
                session.pending_input.push_back(index);
                self.process_pending_input(session)?;
            }
            QueueDirection::Capture => {
                session.pending_capture.push_back(index);
                self.deliver_packets(session);
            }
        }
        Ok(response)
    }

    fn streamon(&mut self, session: &mut Self::Session, queue_type: QueueType) -> IoctlResult<()> {
        let queue = session.queue_mut(queue_type)?;
        if queue.buffers.is_empty() {
            return Err(libc::EINVAL);
        }
        if queue.streaming {
            return Ok(());
        }
        queue.streaming = true;
        debug!("session {}: {:?} streaming", session.id, queue_type);
        self.process_pending_input(session)?;
        self.deliver_packets(session);
        Ok(())
    }

    fn streamoff(&mut self, session: &mut Self::Session, queue_type: QueueType) -> IoctlResult<()> {
        debug!("session {}: {:?} stopped", session.id, queue_type);
        self.reset_encoding(session);
        match queue_type.direction() {
            QueueDirection::Output => session.pending_input.clear(),
            QueueDirection::Capture => session.pending_capture.clear(),
        }
        let queue = session.queue_mut(queue_type)?;
        queue.streaming = false;
        queue.sequence = 0;
        for buffer in &mut queue.buffers {
            buffer.set_queued(false);
        }
        Ok(())
    }

    fn subscribe_event(
        &mut self,
        session: &mut Self::Session,
        event: EventType,
        _flags: SubscribeEventFlags,
    ) -> IoctlResult<()> {
        match event {
            EventType::Eos => {
                session.eos_subscribed = true;
                Ok(())
            }
            _ => Err(libc::EINVAL),
        }
    }

    fn unsubscribe_event(
        &mut self,
        session: &mut Self::Session,
        event: bindings::v4l2_event_subscription,
    ) -> IoctlResult<()> {
        if event.type_ == 0 || event.type_ == bindings::V4L2_EVENT_EOS {
            session.eos_subscribed = false;
        }
        Ok(())
    }

    fn try_encoder_cmd(
        &mut self,
        _session: &Self::Session,
        cmd: bindings::v4l2_encoder_cmd,
    ) -> IoctlResult<bindings::v4l2_encoder_cmd> {
        match cmd.cmd {
            bindings::V4L2_ENC_CMD_START | bindings::V4L2_ENC_CMD_STOP => {
                Ok(bindings::v4l2_encoder_cmd {
                    cmd: cmd.cmd,
                    flags: 0,
                    ..Default::default()
                })
            }
            _ => Err(libc::EINVAL),
        }
    }

    fn encoder_cmd(
        &mut self,
        session: &mut Self::Session,
        cmd: bindings::v4l2_encoder_cmd,
    ) -> IoctlResult<bindings::v4l2_encoder_cmd> {
        let cmd = self.try_encoder_cmd(session, cmd)?;
        match cmd.cmd {
            bindings::V4L2_ENC_CMD_STOP => {
                debug!("session {}: drain requested", session.id);
                self.drain(session)?;
            }
            bindings::V4L2_ENC_CMD_START => {
                if session.stopped {
                    debug!("session {}: restarting after drain", session.id);
                    session.stopped = false;
                    self.process_pending_input(session)?;
                }
            }
            _ => unreachable!("validated by try_encoder_cmd"),
        }
        Ok(cmd)
    }

    fn query_ext_ctrl(
        &mut self,
        session: &Self::Session,
        id: CtrlId,
        flags: QueryCtrlFlags,
    ) -> IoctlResult<bindings::v4l2_query_ext_ctrl> {
        session
            .controls
            .query_ext_ctrl(ctrl_id(id), flags.contains(QueryCtrlFlags::NEXT))
    }

    fn queryctrl(
        &mut self,
        session: &Self::Session,
        id: CtrlId,
        flags: QueryCtrlFlags,
    ) -> IoctlResult<bindings::v4l2_queryctrl> {
        session
            .controls
            .queryctrl(ctrl_id(id), flags.contains(QueryCtrlFlags::NEXT))
    }

    fn querymenu(
        &mut self,
        session: &Self::Session,
        id: u32,
        index: u32,
    ) -> IoctlResult<bindings::v4l2_querymenu> {
        session.controls.querymenu(id, index)
    }

    fn g_ctrl(&mut self, session: &Self::Session, id: u32) -> IoctlResult<bindings::v4l2_control> {
        session.controls.g_ctrl(id)
    }

    fn s_ctrl(
        &mut self,
        session: &mut Self::Session,
        id: u32,
        value: i32,
    ) -> IoctlResult<bindings::v4l2_control> {
        let (control, changes) = session.controls.s_ctrl(id, value)?;
        if changes.bitrate {
            session.update_bitrate();
        }
        Ok(control)
    }

    fn g_ext_ctrls(
        &mut self,
        session: &Self::Session,
        which: CtrlWhich,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &mut Vec<bindings::v4l2_ext_control>,
        _user_regions: Vec<Vec<SgEntry>>,
    ) -> IoctlResult<()> {
        session.controls.g_ext_ctrls(which, ctrls, ctrl_array)
    }

    fn try_ext_ctrls(
        &mut self,
        session: &Self::Session,
        which: CtrlWhich,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &mut Vec<bindings::v4l2_ext_control>,
        _user_regions: Vec<Vec<SgEntry>>,
    ) -> IoctlResult<()> {
        session.controls.try_ext_ctrls(which, ctrls, ctrl_array)
    }

    fn s_ext_ctrls(
        &mut self,
        session: &mut Self::Session,
        which: CtrlWhich,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &mut Vec<bindings::v4l2_ext_control>,
        _user_regions: Vec<Vec<SgEntry>>,
    ) -> IoctlResult<()> {
        let changes = session.controls.s_ext_ctrls(which, ctrls, ctrl_array)?;
        if changes.bitrate {
            session.update_bitrate();
        }
        Ok(())
    }
}
