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

//! Minimal safe wrappers over libavcodec/libavutil.

use std::ffi::{CStr, CString, c_int};
use std::fmt;
use std::ptr;
use std::slice;

use anyhow::bail;
use ffmpeg_sys_next as ff;
pub use ffmpeg_sys_next::{AVPictureType, AVPixelFormat, AVRational};

/// An `AVERROR` code.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct AvError(pub c_int);

impl AvError {
    pub const EAGAIN: AvError = AvError(ff::AVERROR(ff::EAGAIN));
    pub const EOF: AvError = AvError(ff::AVERROR_EOF);
    pub const OPTION_NOT_FOUND: AvError = AvError(ff::AVERROR_OPTION_NOT_FOUND);

    fn check(ret: c_int) -> Result<c_int, AvError> {
        if ret < 0 { Err(AvError(ret)) } else { Ok(ret) }
    }
}

impl fmt::Display for AvError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let mut buf = [0 as libc::c_char; ff::AV_ERROR_MAX_STRING_SIZE as usize];
        // SAFETY: `av_strerror` writes at most `buf.len()` bytes into `buf`.
        let ret = unsafe { ff::av_strerror(self.0, buf.as_mut_ptr(), buf.len()) };
        if ret < 0 {
            return write!(f, "AVERROR({})", self.0);
        }
        // SAFETY: on success `buf` holds a NUL-terminated string.
        let msg = unsafe { CStr::from_ptr(buf.as_ptr()) };
        write!(f, "{}", msg.to_string_lossy())
    }
}

impl std::error::Error for AvError {}

pub type AvResult<T> = Result<T, AvError>;

/// Lowers libav's log verbosity to warnings, which it prints on stderr.
pub fn quiet_logging() {
    // SAFETY: only stores an integer in libav's global log state.
    unsafe { ff::av_log_set_level(ff::AV_LOG_WARNING) };
}

/// A codec descriptor, i.e. one of libavcodec's registered encoders.
#[derive(Clone, Copy)]
pub struct AvCodec(*const ff::AVCodec);

// SAFETY: `AVCodec` is an immutable, process-lifetime descriptor in libavcodec's static table.
unsafe impl Send for AvCodec {}
unsafe impl Sync for AvCodec {}

impl AvCodec {
    pub fn find_encoder_by_name(name: &str) -> Option<AvCodec> {
        let name = CString::new(name).ok()?;
        // SAFETY: `name` is NUL-terminated and outlives the call.
        let codec = unsafe { ff::avcodec_find_encoder_by_name(name.as_ptr()) };
        if codec.is_null() {
            None
        } else {
            Some(AvCodec(codec))
        }
    }

    pub fn name(&self) -> String {
        // SAFETY: `self.0` is non-null (see `find_encoder_by_name`) and `name` is NUL-terminated.
        unsafe { CStr::from_ptr((*self.0).name) }
            .to_string_lossy()
            .into_owned()
    }
}

/// An `AVCodecContext`, configured then opened for encoding.
pub struct AvCodecContext {
    ptr: *mut ff::AVCodecContext,
    opened: bool,
}

// SAFETY: libavcodec contexts are not thread-affine, only concurrent use is forbidden, and all
// calls into libav take `&mut self`.
unsafe impl Send for AvCodecContext {}
unsafe impl Sync for AvCodecContext {}

/// Outcome of [`AvCodecContext::send_frame`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SendResult {
    /// The frame was accepted.
    Sent,
    /// The encoder is full, packets must be received before sending again.
    TryAgain,
}

/// Outcome of [`AvCodecContext::receive_packet`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ReceiveResult {
    /// `packet` was filled.
    Received,
    /// No packet is available yet, more input is needed.
    TryAgain,
    /// The encoder has been fully drained.
    Eof,
}

impl AvCodecContext {
    pub fn new(codec: &AvCodec) -> AvResult<Self> {
        // SAFETY: `codec.0` is a valid descriptor (see `AvCodec`); a null return is handled.
        let ptr = unsafe { ff::avcodec_alloc_context3(codec.0) };
        if ptr.is_null() {
            return Err(AvError(ff::AVERROR(ff::ENOMEM)));
        }
        Ok(AvCodecContext { ptr, opened: false })
    }

    fn inner(&mut self) -> &mut ff::AVCodecContext {
        // SAFETY: `self.ptr` is non-null until `Drop`; `&mut self` makes the reference unique.
        unsafe { &mut *self.ptr }
    }

    pub fn set_dimensions(&mut self, width: u32, height: u32) {
        self.inner().width = width as c_int;
        self.inner().height = height as c_int;
    }

    pub fn set_pix_fmt(&mut self, pix_fmt: AVPixelFormat) {
        self.inner().pix_fmt = pix_fmt;
    }

    pub fn set_time_base(&mut self, time_base: AVRational) {
        self.inner().time_base = time_base;
    }

    pub fn set_framerate(&mut self, framerate: AVRational) {
        self.inner().framerate = framerate;
    }

    pub fn set_bit_rate(&mut self, bit_rate: i64) {
        self.inner().bit_rate = bit_rate;
    }

    pub fn set_gop_size(&mut self, gop_size: i32) {
        self.inner().gop_size = gop_size;
    }

    pub fn set_max_b_frames(&mut self, max_b_frames: i32) {
        self.inner().max_b_frames = max_b_frames;
    }

    pub fn set_level(&mut self, level: i32) {
        self.inner().level = level;
    }

    /// Sets a codec private option (e.g. `preset` for `libx264`).
    pub fn set_private_option(&mut self, name: &str, value: &str) -> AvResult<()> {
        let name = CString::new(name).map_err(|_| AvError(ff::AVERROR(ff::EINVAL)))?;
        let value = CString::new(value).map_err(|_| AvError(ff::AVERROR(ff::EINVAL)))?;
        let priv_data = self.inner().priv_data;
        if priv_data.is_null() {
            return Err(AvError::OPTION_NOT_FOUND);
        }
        // SAFETY: `priv_data` is the codec's `AVClass`-headed option struct, checked non-null;
        // `name` and `value` are NUL-terminated and outlive the call.
        AvError::check(unsafe { ff::av_opt_set(priv_data, name.as_ptr(), value.as_ptr(), 0) })?;
        Ok(())
    }

    pub fn open(&mut self) -> AvResult<()> {
        // SAFETY: `self.ptr` is a valid context; null codec and options are allowed.
        AvError::check(unsafe { ff::avcodec_open2(self.ptr, ptr::null(), ptr::null_mut()) })?;
        self.opened = true;
        Ok(())
    }

    /// Sends `frame` to the encoder, or starts draining it if `frame` is `None`.
    pub fn send_frame(&mut self, frame: Option<&AvFrame>) -> AvResult<SendResult> {
        debug_assert!(self.opened);
        let frame_ptr = frame.map_or(ptr::null(), |f| f.0 as *const _);
        // SAFETY: `self.ptr` is a valid context; `frame_ptr` is null (end of stream) or a valid
        // frame that libav only reads.
        match AvError::check(unsafe { ff::avcodec_send_frame(self.ptr, frame_ptr) }) {
            Ok(_) => Ok(SendResult::Sent),
            Err(AvError::EAGAIN) => Ok(SendResult::TryAgain),
            Err(e) => Err(e),
        }
    }

    pub fn receive_packet(&mut self, packet: &mut AvPacket) -> AvResult<ReceiveResult> {
        debug_assert!(self.opened);
        packet.unref();
        // SAFETY: `self.ptr` is a valid context and `packet.0` a valid, unreferenced packet.
        match AvError::check(unsafe { ff::avcodec_receive_packet(self.ptr, packet.0) }) {
            Ok(_) => Ok(ReceiveResult::Received),
            Err(AvError::EAGAIN) => Ok(ReceiveResult::TryAgain),
            Err(AvError::EOF) => Ok(ReceiveResult::Eof),
            Err(e) => Err(e),
        }
    }
}

impl Drop for AvCodecContext {
    fn drop(&mut self) {
        // SAFETY: `self.ptr` came from `avcodec_alloc_context3` and is freed exactly once here.
        unsafe { ff::avcodec_free_context(&mut self.ptr) };
    }
}

/// An `AVFrame`.
pub struct AvFrame(*mut ff::AVFrame);

// SAFETY: same argument as `AvCodecContext`.
unsafe impl Send for AvFrame {}
unsafe impl Sync for AvFrame {}

impl AvFrame {
    pub fn new() -> AvResult<Self> {
        // SAFETY: takes no arguments; a null return is handled.
        let ptr = unsafe { ff::av_frame_alloc() };
        if ptr.is_null() {
            return Err(AvError(ff::AVERROR(ff::ENOMEM)));
        }
        Ok(AvFrame(ptr))
    }

    fn inner(&mut self) -> &mut ff::AVFrame {
        // SAFETY: `self.0` is non-null until `Drop`; `&mut self` makes the reference unique.
        unsafe { &mut *self.0 }
    }

    /// Allocates a `width` x `height` buffer of `format` in system memory.
    pub fn alloc_buffer(&mut self, format: AVPixelFormat, width: u32, height: u32) -> AvResult<()> {
        self.inner().format = format as c_int;
        self.inner().width = width as c_int;
        self.inner().height = height as c_int;
        // SAFETY: `self.0` is a valid frame with `format`, `width` and `height` set.
        AvError::check(unsafe { ff::av_frame_get_buffer(self.0, 0) })?;
        Ok(())
    }

    /// Ensures the frame's buffers are not shared with the encoder before writing into them.
    pub fn make_writable(&mut self) -> AvResult<()> {
        // SAFETY: `self.0` is a valid frame.
        AvError::check(unsafe { ff::av_frame_make_writable(self.0) })?;
        Ok(())
    }

    /// Fills `lines` lines of `bytes_per_line` bytes of plane `plane_idx`, calling
    /// `read_line(line, to)` for each line.
    pub fn fill_plane(
        &mut self,
        plane_idx: usize,
        bytes_per_line: usize,
        lines: usize,
        mut read_line: impl FnMut(usize, &mut [u8]) -> anyhow::Result<()>,
    ) -> anyhow::Result<()> {
        let frame = self.inner();
        if plane_idx >= frame.data.len() {
            bail!("plane {plane_idx}: index out of bounds");
        }
        let data = frame.data[plane_idx];
        let linesize = frame.linesize[plane_idx];
        if data.is_null() || linesize < bytes_per_line as c_int {
            bail!("plane {plane_idx}: destination unavailable");
        }
        let linesize = linesize as usize;
        for line in 0..lines {
            // SAFETY: `data` holds at least `lines` lines of `linesize` bytes, allocated by
            // `av_frame_get_buffer` and owned by this frame after `make_writable`; `&mut self`
            // makes the slice unique.
            let to =
                unsafe { slice::from_raw_parts_mut(data.add(line * linesize), bytes_per_line) };
            read_line(line, to)?;
        }
        Ok(())
    }

    pub fn set_pts(&mut self, pts: i64) {
        self.inner().pts = pts;
    }

    pub fn set_pict_type(&mut self, pict_type: AVPictureType) {
        self.inner().pict_type = pict_type;
    }
}

impl Drop for AvFrame {
    fn drop(&mut self) {
        // SAFETY: `self.0` came from `av_frame_alloc` and is freed exactly once here.
        unsafe { ff::av_frame_free(&mut self.0) };
    }
}

/// An `AVPacket`.
pub struct AvPacket(*mut ff::AVPacket);

// SAFETY: same argument as `AvCodecContext`.
unsafe impl Send for AvPacket {}
unsafe impl Sync for AvPacket {}

impl AvPacket {
    pub fn new() -> AvResult<Self> {
        // SAFETY: takes no arguments; a null return is handled.
        let ptr = unsafe { ff::av_packet_alloc() };
        if ptr.is_null() {
            return Err(AvError(ff::AVERROR(ff::ENOMEM)));
        }
        Ok(AvPacket(ptr))
    }

    fn inner(&self) -> &ff::AVPacket {
        // SAFETY: `self.0` is non-null until `Drop`; libav only touches the packet during calls
        // that take `&mut self`.
        unsafe { &*self.0 }
    }

    pub fn data(&self) -> &[u8] {
        let packet = self.inner();
        if packet.data.is_null() || packet.size <= 0 {
            return &[];
        }
        // SAFETY: `data` points to `size` bytes owned by the packet (checked above); the slice
        // borrows `self`, so it cannot outlive the next `unref`.
        unsafe { std::slice::from_raw_parts(packet.data, packet.size as usize) }
    }

    pub fn pts(&self) -> i64 {
        self.inner().pts
    }

    pub fn is_keyframe(&self) -> bool {
        self.inner().flags & ff::AV_PKT_FLAG_KEY != 0
    }

    pub fn unref(&mut self) {
        // SAFETY: `self.0` is a valid packet.
        unsafe { ff::av_packet_unref(self.0) };
    }
}

impl Drop for AvPacket {
    fn drop(&mut self) {
        // SAFETY: `self.0` came from `av_packet_alloc` and is freed exactly once here.
        unsafe { ff::av_packet_free(&mut self.0) };
    }
}
