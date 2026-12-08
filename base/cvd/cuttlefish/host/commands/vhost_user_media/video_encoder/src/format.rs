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

use v4l2r::PixelFormat;

/// `V4L2_PIX_FMT_NV12` (`NM12`): https://www.kernel.org/doc/html/v4.9/media/uapi/v4l/pixfmt-nv12.html
pub struct Nv12M;

impl Nv12M {
    pub const PIXEL_FORMAT: PixelFormat = PixelFormat::from_fourcc(b"NM12");
    pub const DESCRIPTION: &'static str = "Y/UV 4:2:0 (N-C)";
    pub const NUM_PLANES: usize = 2;

    pub fn bytes_per_line(width: u32) -> u32 {
        width
    }

    pub fn plane_lines(height: u32) -> [u32; Self::NUM_PLANES] {
        [height, height.div_ceil(2)]
    }

    pub fn plane_sizes(width: u32, height: u32) -> [u32; Self::NUM_PLANES] {
        Self::plane_lines(height).map(|lines| Self::bytes_per_line(width) * lines)
    }
}

/// `V4L2_PIX_FMT_H264` (`H264`): https://www.kernel.org/doc/html/v5.10/userspace-api/media/v4l/pixfmt-compressed.html
pub struct H264;

impl H264 {
    pub const PIXEL_FORMAT: PixelFormat = PixelFormat::from_fourcc(b"H264");
    pub const DESCRIPTION: &'static str = "H.264";

    pub fn buffer_size(width: u32, height: u32) -> u32 {
        const MIN: u32 = 256 * 1024;
        (width * height * 3 / 2).max(MIN)
    }
}
