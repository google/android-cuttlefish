use anyhow::Result;
use zerocopy::byteorder::little_endian::{U32 as Le32, U64 as Le64};

use crate::mixer::AudioMixer;
use crate::vhu_sound::Config;
use crate::virtio_snd::{
    VirtioSndChmap, VirtioSndChmapInfo, VirtioSndConfig, VirtioSndCtlInfo, VirtioSndDirection,
    VirtioSndInfo, VirtioSndJackInfo, VirtioSndPcmFormat, VirtioSndPcmInfo, VirtioSndPcmRate,
};

pub fn new_audio_mixer() -> Result<AudioMixer> {
    Ok(AudioMixer::new())
}

pub fn load_config() -> Result<Config> {
    Ok(Config {
        snd_config: SND_CONFIG,
        jacks: JACKS.into(),
        streams: PCM_STREAMS.into(),
        chmaps: CHMAPS.into(),
        controls: CONTROLS.into(),
    })
}

const JACKS: [VirtioSndJackInfo; 0] = [];
const PCM_STREAMS: [VirtioSndPcmInfo; 2] = [
    VirtioSndPcmInfo {
        hdr: VirtioSndInfo {
            hda_fn_nid: Le32::ZERO,
        },
        features: Le32::ZERO,
        formats: Le64::new(
            (1u64 << VirtioSndPcmFormat::S8 as u8)
                | (1u64 << VirtioSndPcmFormat::S16 as u8)
                | (1u64 << VirtioSndPcmFormat::S24 as u8)
                | (1u64 << VirtioSndPcmFormat::S32 as u8),
        ),
        rates: Le64::new(
            (1u64 << VirtioSndPcmRate::R5512 as u8)
                | (1u64 << VirtioSndPcmRate::R8000 as u8)
                | (1u64 << VirtioSndPcmRate::R11025 as u8)
                | (1u64 << VirtioSndPcmRate::R16000 as u8)
                | (1u64 << VirtioSndPcmRate::R22050 as u8)
                | (1u64 << VirtioSndPcmRate::R32000 as u8)
                | (1u64 << VirtioSndPcmRate::R44100 as u8)
                | (1u64 << VirtioSndPcmRate::R48000 as u8)
                | (1u64 << VirtioSndPcmRate::R64000 as u8)
                | (1u64 << VirtioSndPcmRate::R88200 as u8)
                | (1u64 << VirtioSndPcmRate::R96000 as u8)
                | (1u64 << VirtioSndPcmRate::R176400 as u8)
                | (1u64 << VirtioSndPcmRate::R192000 as u8)
                | (1u64 << VirtioSndPcmRate::R384000 as u8),
        ),
        direction: VirtioSndDirection::Input as u8,
        channels_min: 1u8,
        channels_max: 2u8,
        padding: [0u8; 5],
    },
    VirtioSndPcmInfo {
        hdr: VirtioSndInfo {
            hda_fn_nid: Le32::ZERO,
        },
        features: Le32::ZERO,
        formats: Le64::new(
            (1u64 << VirtioSndPcmFormat::S8 as u8)
                | (1u64 << VirtioSndPcmFormat::S16 as u8)
                | (1u64 << VirtioSndPcmFormat::S24 as u8)
                | (1u64 << VirtioSndPcmFormat::S32 as u8),
        ),
        rates: Le64::new(
            (1u64 << VirtioSndPcmRate::R5512 as u8)
                | (1u64 << VirtioSndPcmRate::R8000 as u8)
                | (1u64 << VirtioSndPcmRate::R11025 as u8)
                | (1u64 << VirtioSndPcmRate::R16000 as u8)
                | (1u64 << VirtioSndPcmRate::R22050 as u8)
                | (1u64 << VirtioSndPcmRate::R32000 as u8)
                | (1u64 << VirtioSndPcmRate::R44100 as u8)
                | (1u64 << VirtioSndPcmRate::R48000 as u8)
                | (1u64 << VirtioSndPcmRate::R64000 as u8)
                | (1u64 << VirtioSndPcmRate::R88200 as u8)
                | (1u64 << VirtioSndPcmRate::R96000 as u8)
                | (1u64 << VirtioSndPcmRate::R176400 as u8)
                | (1u64 << VirtioSndPcmRate::R192000 as u8)
                | (1u64 << VirtioSndPcmRate::R384000 as u8),
        ),
        direction: VirtioSndDirection::Output as u8,
        channels_min: 1u8,
        channels_max: 2u8,
        padding: [0u8; 5],
    },
];
const CHMAPS: [VirtioSndChmapInfo; 4] = [
    VirtioSndChmapInfo {
        hdr: VirtioSndInfo {
            hda_fn_nid: Le32::ZERO,
        },
        direction: VirtioSndDirection::Output as u8,
        channels: 1,
        positions: [
            VirtioSndChmap::Mono as u8,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
        ],
    },
    VirtioSndChmapInfo {
        hdr: VirtioSndInfo {
            hda_fn_nid: Le32::ZERO,
        },
        direction: VirtioSndDirection::Output as u8,
        channels: 2,
        positions: [
            VirtioSndChmap::FrontLeft as u8,
            VirtioSndChmap::FrontRight as u8,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
        ],
    },
    VirtioSndChmapInfo {
        hdr: VirtioSndInfo {
            hda_fn_nid: Le32::ZERO,
        },
        direction: VirtioSndDirection::Input as u8,
        channels: 1,
        positions: [
            VirtioSndChmap::Mono as u8,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
        ],
    },
    VirtioSndChmapInfo {
        hdr: VirtioSndInfo {
            hda_fn_nid: Le32::ZERO,
        },
        direction: VirtioSndDirection::Input as u8,
        channels: 2,
        positions: [
            VirtioSndChmap::FrontLeft as u8,
            VirtioSndChmap::FrontRight as u8,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
        ],
    },
];
const CONTROLS: [VirtioSndCtlInfo; 0] = [];

const SND_CONFIG: VirtioSndConfig = VirtioSndConfig {
    jacks: Le32::new(JACKS.len() as u32),
    streams: Le32::new(PCM_STREAMS.len() as u32),
    chmaps: Le32::new(CHMAPS.len() as u32),
    controls: Le32::new(CONTROLS.len() as u32),
};
