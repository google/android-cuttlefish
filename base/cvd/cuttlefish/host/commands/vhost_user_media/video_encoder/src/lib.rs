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

use std::path::Path;
use std::sync::{Arc, RwLock};

use thiserror::Error;
use vhost_user_backend::VhostUserDaemon;
use vhu_media::VhuMediaBackend;
use virtio_media::protocol::VirtioMediaDeviceConfig;
use vm_memory::{GuestMemoryAtomic, GuestMemoryMmap};

pub mod controls;
pub mod device;
pub mod ffmpeg;
pub mod format;
pub mod memory;

pub use device::VideoEncoderDevice;
pub use ffmpeg::{ENCODERS_SUPPORTED, EncoderError, FfmpegEncoder};

#[derive(Debug, Error)]
pub enum Error {
    #[error("Could not create daemon: {0}")]
    CouldNotCreateDaemon(vhost_user_backend::Error),
    #[error("Fatal error: {0}")]
    ServeFailed(vhost_user_backend::Error),
}

pub type Result<T> = std::result::Result<T, Error>;

/// `VFL_TYPE_VIDEO` from the Linux V4L2 UAPI.
const VFL_TYPE_VIDEO: u32 = 0;

/// Builds the virtio-media device configuration advertised to the guest.
fn device_config(card_name: &str) -> VirtioMediaDeviceConfig {
    let mut card = [0u8; 32];
    let len = card_name.len().min(card.len());
    card[..len].copy_from_slice(&card_name.as_bytes()[..len]);
    VirtioMediaDeviceConfig {
        device_caps: device::device_caps(),
        device_type: VFL_TYPE_VIDEO,
        card,
    }
}

/// Serves a virtio-media encoder device over the vhost-user socket at `socket_path`.
pub fn serve<F>(socket_path: &Path, card_name: &str, create_ffmpeg_encoder: F) -> Result<()>
where
    F: Fn() -> FfmpegEncoder + Clone + Send + Sync + 'static,
{
    loop {
        let create_ffmpeg_encoder = create_ffmpeg_encoder.clone();
        let backend = Arc::new(RwLock::new(VhuMediaBackend::new(
            device_config(card_name),
            move |event_queue, _host_mapper, guest_mem| {
                VideoEncoderDevice::new(create_ffmpeg_encoder(), event_queue, guest_mem)
            },
        )));
        let mut daemon = VhostUserDaemon::new(
            String::from("vhost-user-media-backend"),
            backend,
            GuestMemoryAtomic::new(GuestMemoryMmap::new()),
        )
        .map_err(Error::CouldNotCreateDaemon)?;
        log::info!("vhost-user-media-backend daemon started");
        daemon.serve(socket_path).map_err(Error::ServeFailed)?;
        log::info!("vhost-user-media-backend daemon closed gracefully");
    }
}
