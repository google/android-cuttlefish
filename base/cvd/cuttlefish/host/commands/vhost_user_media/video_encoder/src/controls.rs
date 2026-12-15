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

//! Codec controls (`V4L2_CTRL_CLASS_CODEC`) of the encoder.
//
// TODO(b/593540166): port onto the emulated camera's generic `ControlSet` once it is shared by
// all vhost-user-media devices.

use v4l2r::bindings;
use v4l2r::ioctl::CtrlWhich;
use virtio_media::ioctl::IoctlResult;

/// H.264 profiles, mirroring `V4L2_MPEG_VIDEO_H264_PROFILE_*`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum H264Profile {
    Baseline,
    #[default]
    ConstrainedBaseline,
    Main,
    High,
}

/// H.264 levels, mirroring `V4L2_MPEG_VIDEO_H264_LEVEL_*`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum H264Level {
    L1_0,
    L1B,
    L1_1,
    L1_2,
    L1_3,
    L2_0,
    L2_1,
    L2_2,
    L3_0,
    L3_1,
    L3_2,
    L4_0,
    #[default]
    L4_1,
    L4_2,
    L5_0,
    L5_1,
}

impl H264Level {
    pub fn level_idc(self) -> i32 {
        match self {
            H264Level::L1_0 => 10,
            H264Level::L1B => 9,
            H264Level::L1_1 => 11,
            H264Level::L1_2 => 12,
            H264Level::L1_3 => 13,
            H264Level::L2_0 => 20,
            H264Level::L2_1 => 21,
            H264Level::L2_2 => 22,
            H264Level::L3_0 => 30,
            H264Level::L3_1 => 31,
            H264Level::L3_2 => 32,
            H264Level::L4_0 => 40,
            H264Level::L4_1 => 41,
            H264Level::L4_2 => 42,
            H264Level::L5_0 => 50,
            H264Level::L5_1 => 51,
        }
    }
}

/// Rust equivalent of the `V4L2_CTRL_ID2WHICH` C macro.
const fn v4l2_ctrl_id2which(id: u32) -> u32 {
    id & 0x0fff0000
}

/// Control types, mirrors `V4L2_CTRL_TYPE_*`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ControlType {
    Integer,
    Menu,
    Button,
}

impl ControlType {
    fn v4l2(self) -> u32 {
        match self {
            ControlType::Integer => bindings::v4l2_ctrl_type_V4L2_CTRL_TYPE_INTEGER,
            ControlType::Menu => bindings::v4l2_ctrl_type_V4L2_CTRL_TYPE_MENU,
            ControlType::Button => bindings::v4l2_ctrl_type_V4L2_CTRL_TYPE_BUTTON,
        }
    }
}

/// Static description of a control.
struct Descriptor {
    id: u32,
    type_: ControlType,
    name: &'static str,
    minimum: i64,
    maximum: i64,
    step: u64,
    default_value: i64,
    flags: u32,
    menu: &'static [&'static str],
}

const H264_PROFILE_MENU: [&str; 5] = [
    "Baseline",
    "Constrained Baseline",
    "Main",
    "Extended",
    "High",
];

const H264_LEVEL_MENU: [&str; 16] = [
    "1", "1b", "1.1", "1.2", "1.3", "2", "2.1", "2.2", "3", "3.1", "3.2", "4", "4.1", "4.2", "5",
    "5.1",
];

const BITRATE_DEFAULT: i64 = 4_000_000;
const BITRATE_MAX: i64 = 200_000_000;

/// The controls, sorted by id as `V4L2_CTRL_FLAG_NEXT_CTRL` enumeration requires.
const DESCRIPTORS: [Descriptor; 5] = [
    Descriptor {
        id: bindings::V4L2_CID_MPEG_VIDEO_GOP_SIZE,
        type_: ControlType::Integer,
        name: "GOP Size",
        minimum: 0,
        maximum: 65535,
        step: 1,
        default_value: 30,
        flags: 0,
        menu: &[],
    },
    Descriptor {
        id: bindings::V4L2_CID_MPEG_VIDEO_BITRATE,
        type_: ControlType::Integer,
        name: "Video Bitrate",
        minimum: 1,
        maximum: BITRATE_MAX,
        step: 1,
        default_value: BITRATE_DEFAULT,
        flags: 0,
        menu: &[],
    },
    Descriptor {
        id: bindings::V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME,
        type_: ControlType::Button,
        name: "Force Key Frame",
        minimum: 0,
        maximum: 0,
        step: 0,
        default_value: 0,
        flags: bindings::V4L2_CTRL_FLAG_WRITE_ONLY | bindings::V4L2_CTRL_FLAG_EXECUTE_ON_WRITE,
        menu: &[],
    },
    Descriptor {
        id: bindings::V4L2_CID_MPEG_VIDEO_H264_LEVEL,
        type_: ControlType::Menu,
        name: "H264 Level",
        minimum: bindings::v4l2_mpeg_video_h264_level_V4L2_MPEG_VIDEO_H264_LEVEL_1_0 as i64,
        maximum: bindings::v4l2_mpeg_video_h264_level_V4L2_MPEG_VIDEO_H264_LEVEL_5_1 as i64,
        step: 1,
        default_value: bindings::v4l2_mpeg_video_h264_level_V4L2_MPEG_VIDEO_H264_LEVEL_4_1 as i64,
        flags: 0,
        menu: &H264_LEVEL_MENU,
    },
    Descriptor {
        id: bindings::V4L2_CID_MPEG_VIDEO_H264_PROFILE,
        type_: ControlType::Menu,
        name: "H264 Profile",
        minimum: bindings::v4l2_mpeg_video_h264_profile_V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE
            as i64,
        maximum: bindings::v4l2_mpeg_video_h264_profile_V4L2_MPEG_VIDEO_H264_PROFILE_HIGH as i64,
        step: 1,
        default_value:
            bindings::v4l2_mpeg_video_h264_profile_V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE
                as i64,
        flags: 0,
        menu: &H264_PROFILE_MENU,
    },
];

/// Formats a NUL-padded 32-byte name.
fn ctrl_name(name: &str) -> [u8; 32] {
    let mut out = [0u8; 32];
    let len = name.len().min(31);
    out[..len].copy_from_slice(&name.as_bytes()[..len]);
    out
}

fn descriptor(id: u32) -> Option<&'static Descriptor> {
    DESCRIPTORS.iter().find(|d| d.id == id)
}

impl Descriptor {
    /// Validates `value` for this control, returning the errno `S_CTRL` reports.
    fn validate(&self, value: i64) -> Result<(), i32> {
        match self.type_ {
            ControlType::Button => Ok(()),
            ControlType::Menu => {
                // The `Extended` profile is not supported by the encoder.
                let unsupported = self.id == bindings::V4L2_CID_MPEG_VIDEO_H264_PROFILE
                    && value
                        == bindings::v4l2_mpeg_video_h264_profile_V4L2_MPEG_VIDEO_H264_PROFILE_EXTENDED
                            as i64;
                if value < self.minimum || value > self.maximum || unsupported {
                    Err(libc::EINVAL)
                } else {
                    Ok(())
                }
            }
            ControlType::Integer => {
                if value < self.minimum || value > self.maximum {
                    Err(libc::ERANGE)
                } else {
                    Ok(())
                }
            }
        }
    }

    fn query_ext_ctrl(&self) -> bindings::v4l2_query_ext_ctrl {
        bindings::v4l2_query_ext_ctrl {
            id: self.id,
            type_: self.type_.v4l2(),
            name: ctrl_name(self.name).map(|b| b as _),
            minimum: self.minimum,
            maximum: self.maximum,
            step: self.step,
            default_value: self.default_value,
            flags: self.flags,
            elems: 1,
            elem_size: std::mem::size_of::<i32>() as u32,
            ..Default::default()
        }
    }
}

fn class_query_ext_ctrl() -> bindings::v4l2_query_ext_ctrl {
    bindings::v4l2_query_ext_ctrl {
        id: bindings::V4L2_CID_CODEC_CLASS,
        type_: bindings::v4l2_ctrl_type_V4L2_CTRL_TYPE_CTRL_CLASS,
        name: ctrl_name("Codec Controls").map(|b| b as _),
        flags: bindings::V4L2_CTRL_FLAG_READ_ONLY | bindings::V4L2_CTRL_FLAG_WRITE_ONLY,
        elems: 1,
        elem_size: std::mem::size_of::<i32>() as u32,
        ..Default::default()
    }
}

/// Current values of the encoder controls, in the units of the V4L2 API.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EncoderControls {
    pub bitrate: i64,
    pub gop_size: i64,
    pub h264_profile: i64,
    pub h264_level: i64,
    pub force_keyframe: bool,
}

impl Default for EncoderControls {
    fn default() -> Self {
        let default = |id| descriptor(id).map_or(0, |d| d.default_value);
        EncoderControls {
            bitrate: default(bindings::V4L2_CID_MPEG_VIDEO_BITRATE),
            gop_size: default(bindings::V4L2_CID_MPEG_VIDEO_GOP_SIZE),
            h264_profile: default(bindings::V4L2_CID_MPEG_VIDEO_H264_PROFILE),
            h264_level: default(bindings::V4L2_CID_MPEG_VIDEO_H264_LEVEL),
            force_keyframe: false,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct ControlChanges {
    pub bitrate: bool,
}

impl EncoderControls {
    pub fn h264_profile(&self) -> H264Profile {
        // Values of `enum v4l2_mpeg_video_h264_profile`, `Extended (3)` is not supported.
        match self.h264_profile {
            0 => H264Profile::Baseline,
            2 => H264Profile::Main,
            4 => H264Profile::High,
            _ => H264Profile::ConstrainedBaseline,
        }
    }

    pub fn h264_level(&self) -> H264Level {
        // Values of `enum v4l2_mpeg_video_h264_level`.
        const LEVELS: [H264Level; 16] = [
            H264Level::L1_0,
            H264Level::L1B,
            H264Level::L1_1,
            H264Level::L1_2,
            H264Level::L1_3,
            H264Level::L2_0,
            H264Level::L2_1,
            H264Level::L2_2,
            H264Level::L3_0,
            H264Level::L3_1,
            H264Level::L3_2,
            H264Level::L4_0,
            H264Level::L4_1,
            H264Level::L4_2,
            H264Level::L5_0,
            H264Level::L5_1,
        ];
        usize::try_from(self.h264_level)
            .ok()
            .and_then(|i| LEVELS.get(i).copied())
            .unwrap_or_default()
    }

    pub fn take_force_keyframe(&mut self) -> bool {
        std::mem::take(&mut self.force_keyframe)
    }

    fn value(&self, id: u32) -> Option<i64> {
        Some(match id {
            bindings::V4L2_CID_MPEG_VIDEO_GOP_SIZE => self.gop_size,
            bindings::V4L2_CID_MPEG_VIDEO_BITRATE => self.bitrate,
            bindings::V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME => 0,
            bindings::V4L2_CID_MPEG_VIDEO_H264_LEVEL => self.h264_level,
            bindings::V4L2_CID_MPEG_VIDEO_H264_PROFILE => self.h264_profile,
            _ => return None,
        })
    }

    fn set_validated(&mut self, id: u32, value: i64, changes: &mut ControlChanges) {
        match id {
            bindings::V4L2_CID_MPEG_VIDEO_GOP_SIZE => self.gop_size = value,
            bindings::V4L2_CID_MPEG_VIDEO_BITRATE => {
                changes.bitrate |= self.bitrate != value;
                self.bitrate = value;
            }
            bindings::V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME => self.force_keyframe = true,
            bindings::V4L2_CID_MPEG_VIDEO_H264_LEVEL => self.h264_level = value,
            bindings::V4L2_CID_MPEG_VIDEO_H264_PROFILE => self.h264_profile = value,
            _ => (),
        }
    }

    pub fn query_ext_ctrl(
        &self,
        id: u32,
        next: bool,
    ) -> IoctlResult<bindings::v4l2_query_ext_ctrl> {
        let id = if next {
            std::iter::once(bindings::V4L2_CID_CODEC_CLASS)
                .chain(DESCRIPTORS.iter().map(|d| d.id))
                .find(|&candidate| candidate > id)
                .ok_or(libc::EINVAL)?
        } else {
            id
        };
        if id == bindings::V4L2_CID_CODEC_CLASS {
            return Ok(class_query_ext_ctrl());
        }
        descriptor(id)
            .map(Descriptor::query_ext_ctrl)
            .ok_or(libc::EINVAL)
    }

    pub fn queryctrl(&self, id: u32, next: bool) -> IoctlResult<bindings::v4l2_queryctrl> {
        let ext = self.query_ext_ctrl(id, next)?;
        Ok(bindings::v4l2_queryctrl {
            id: ext.id,
            type_: ext.type_,
            name: ext.name.map(|b| b as _),
            minimum: ext.minimum as i32,
            maximum: ext.maximum as i32,
            step: ext.step as i32,
            default_value: ext.default_value as i32,
            flags: ext.flags,
            ..Default::default()
        })
    }

    pub fn querymenu(&self, id: u32, index: u32) -> IoctlResult<bindings::v4l2_querymenu> {
        let descriptor = descriptor(id).ok_or(libc::EINVAL)?;
        if descriptor.type_ != ControlType::Menu {
            return Err(libc::EINVAL);
        }
        descriptor.validate(index as i64)?;
        let name = descriptor.menu.get(index as usize).ok_or(libc::EINVAL)?;
        Ok(bindings::v4l2_querymenu {
            id,
            index,
            __bindgen_anon_1: bindings::v4l2_querymenu__bindgen_ty_1 {
                name: ctrl_name(name),
            },
            ..Default::default()
        })
    }

    pub fn g_ctrl(&self, id: u32) -> IoctlResult<bindings::v4l2_control> {
        if id == bindings::V4L2_CID_CODEC_CLASS {
            return Err(libc::EACCES);
        }
        let descriptor = descriptor(id).ok_or(libc::EINVAL)?;
        if descriptor.flags & bindings::V4L2_CTRL_FLAG_WRITE_ONLY != 0 {
            return Err(libc::EACCES);
        }
        Ok(bindings::v4l2_control {
            id,
            value: self.value(id).ok_or(libc::EINVAL)? as i32,
        })
    }

    pub fn s_ctrl(
        &mut self,
        id: u32,
        value: i32,
    ) -> IoctlResult<(bindings::v4l2_control, ControlChanges)> {
        if id == bindings::V4L2_CID_CODEC_CLASS {
            return Err(libc::EACCES);
        }
        let descriptor = descriptor(id).ok_or(libc::EINVAL)?;
        descriptor.validate(value as i64)?;
        let mut changes = ControlChanges::default();
        self.set_validated(id, value as i64, &mut changes);
        let control = bindings::v4l2_control {
            id,
            value: self.value(id).unwrap_or(0) as i32,
        };
        Ok((control, changes))
    }

    fn check_which(
        which: &CtrlWhich,
        allow_default: bool,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &[bindings::v4l2_ext_control],
    ) -> IoctlResult<()> {
        match which {
            CtrlWhich::Current => Ok(()),
            CtrlWhich::Default if allow_default => Ok(()),
            CtrlWhich::Class(class) if *class == bindings::V4L2_CTRL_CLASS_CODEC => {
                for (idx, ctrl) in ctrl_array.iter().enumerate() {
                    if v4l2_ctrl_id2which(ctrl.id) != *class {
                        ctrls.error_idx = idx as u32;
                        return Err(libc::EINVAL);
                    }
                }
                Ok(())
            }
            _ => {
                ctrls.error_idx = ctrls.count;
                Err(libc::EINVAL)
            }
        }
    }

    pub fn g_ext_ctrls(
        &self,
        which: CtrlWhich,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &mut [bindings::v4l2_ext_control],
    ) -> IoctlResult<()> {
        Self::check_which(&which, true, ctrls, ctrl_array)?;
        for ctrl in ctrl_array.iter_mut() {
            if ctrl.id == bindings::V4L2_CID_CODEC_CLASS {
                ctrls.error_idx = ctrls.count;
                return Err(libc::EACCES);
            }
            let Some(descriptor) = descriptor(ctrl.id) else {
                ctrls.error_idx = ctrls.count;
                return Err(libc::EINVAL);
            };
            let value = match which {
                CtrlWhich::Default => descriptor.default_value,
                _ => self.value(ctrl.id).unwrap_or(0),
            };
            ctrl.__bindgen_anon_1.value = value as i32;
        }
        ctrls.error_idx = ctrls.count;
        Ok(())
    }

    pub fn try_ext_ctrls(
        &self,
        which: CtrlWhich,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &mut [bindings::v4l2_ext_control],
    ) -> IoctlResult<()> {
        Self::check_which(&which, false, ctrls, ctrl_array)?;
        for (idx, ctrl) in ctrl_array.iter().enumerate() {
            if ctrl.id == bindings::V4L2_CID_CODEC_CLASS {
                ctrls.error_idx = idx as u32;
                return Err(libc::EACCES);
            }
            let Some(descriptor) = descriptor(ctrl.id) else {
                ctrls.error_idx = idx as u32;
                return Err(libc::EINVAL);
            };
            // SAFETY: all our controls are 32-bit integers or menus.
            let value = unsafe { ctrl.__bindgen_anon_1.value } as i64;
            if let Err(e) = descriptor.validate(value) {
                ctrls.error_idx = idx as u32;
                return Err(e);
            }
        }
        ctrls.error_idx = ctrls.count;
        Ok(())
    }

    pub fn s_ext_ctrls(
        &mut self,
        which: CtrlWhich,
        ctrls: &mut bindings::v4l2_ext_controls,
        ctrl_array: &mut [bindings::v4l2_ext_control],
    ) -> IoctlResult<ControlChanges> {
        self.try_ext_ctrls(which, ctrls, ctrl_array).map_err(|e| {
            ctrls.error_idx = ctrls.count;
            e
        })?;
        let mut changes = ControlChanges::default();
        for ctrl in ctrl_array.iter_mut() {
            // SAFETY: all our controls are 32-bit integers or menus.
            let value = unsafe { ctrl.__bindgen_anon_1.value } as i64;
            self.set_validated(ctrl.id, value, &mut changes);
            ctrl.__bindgen_anon_1.value = self.value(ctrl.id).unwrap_or(0) as i32;
        }
        ctrls.error_idx = ctrls.count;
        Ok(changes)
    }
}
