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

//! `V4L2_CID_EXPOSURE_ABSOLUTE`: sensor exposure time in 100-microsecond units.

use v4l2r::bindings;

use crate::control::{Control, ControlDescriptor};
use crate::render_params::{Exposure, RenderParams};

/// Read-write integer control backed by [`Exposure`].
#[derive(Debug, Default)]
pub struct ExposureAbsoluteControl {
    exposure: Exposure,
}

impl ExposureAbsoluteControl {
    pub fn new() -> Self {
        Self::default()
    }
}

impl Control for ExposureAbsoluteControl {
    fn id(&self) -> u32 {
        bindings::V4L2_CID_EXPOSURE_ABSOLUTE
    }

    fn descriptor(&self) -> ControlDescriptor {
        ControlDescriptor {
            type_: bindings::v4l2_ctrl_type_V4L2_CTRL_TYPE_INTEGER,
            name: "Exposure Time, Absolute",
            minimum: Exposure::MIN as i64,
            maximum: Exposure::MAX as i64,
            step: 1,
            default_value: Exposure::DEFAULT as i64,
            flags: 0,
        }
    }

    fn value(&self) -> i64 {
        self.exposure.value() as i64
    }

    fn validate(&self, value: i64) -> Result<(), i32> {
        let value = i32::try_from(value).map_err(|_| libc::ERANGE)?;
        Exposure::new(value).map(|_| ())
    }

    fn set(&mut self, value: i64) -> Result<bool, i32> {
        let value = i32::try_from(value).map_err(|_| libc::ERANGE)?;
        let exposure = Exposure::new(value)?;
        let changed = self.exposure != exposure;
        self.exposure = exposure;
        Ok(changed)
    }

    fn apply(&self, params: &mut RenderParams) {
        params.exposure = self.exposure;
    }
}
