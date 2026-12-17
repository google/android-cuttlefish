use std::io::{Read, Write};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::{spawn, JoinHandle};
use std::time::{Duration, Instant};

use anyhow::{anyhow, Result};

use crate::virtio_snd::{
    bits_per_sample, VirtioSndPcmFormat, VirtioSndPcmRate, VirtioSndPcmSetParams,
};

#[derive(Clone, Copy, Default)]
pub struct PcmParams {
    #[expect(
        dead_code,
        reason = "TODO(b/581515645): use when resampling/mixing is implemented"
    )]
    pub channels: usize,
    #[expect(
        dead_code,
        reason = "TODO(b/581515645): use when PCM format conversion is implemented"
    )]
    pub format: VirtioSndPcmFormat,
    pub bytes_per_frame: usize,
    pub rate: u64,
}

impl TryFrom<&VirtioSndPcmSetParams> for PcmParams {
    type Error = anyhow::Error;

    fn try_from(params: &VirtioSndPcmSetParams) -> Result<Self> {
        Ok(PcmParams {
            channels: params.channels as usize,
            format: params.format.try_into()?,
            bytes_per_frame: bits_per_sample(params.format.try_into()?) * params.channels as usize
                / 8,
            rate: VirtioSndPcmRate::try_from(params.rate)?.rate(),
        })
    }
}

#[derive(Clone)]
pub struct AudioMixer {}

impl AudioMixer {
    pub fn new() -> Self {
        Self {}
    }

    /// Create a new paused player
    pub fn new_player<R: Read + Send + 'static>(
        &self,
        params: PcmParams,
        reader: R,
    ) -> AudioPlayer {
        AudioPlayer::new(params, reader)
    }

    /// Create a new active recorder
    pub fn new_recorder<W: Write + Send + 'static>(
        &self,
        params: PcmParams,
        writer: W,
    ) -> AudioRecorder {
        AudioRecorder::new(params, writer)
    }
}

/// The audio player consumes audio data from a reader in a given format and sampling rate (chosen
/// by the driver), converts it to the audio mixer's preferred format and rate and makes it
/// available to the mixer. It continuously (in a background thread) reads PCM samples from the
/// given reader, converts it if necessary and, when playing, makes it available to the mixer. The
/// thread exits when the reader returns EOF or when the player is stopped.
pub struct AudioPlayer {
    thread: JoinHandle<()>,
    stopped: Arc<AtomicBool>,
}

impl AudioPlayer {
    /// Create a new paused player
    fn new<R: Read + Send + 'static>(params: PcmParams, reader: R) -> Self {
        let stopped = Arc::new(AtomicBool::new(false));
        let stopped_clone = stopped.clone();
        Self {
            thread: spawn(move || Self::resampling_loop(params, reader, stopped_clone).unwrap()),
            stopped,
        }
    }

    /// Make the converted audio stream available to the mixer.
    pub fn play(&self) {}

    /// Make the converted audio stream unavailable to the mixer. The reader is still consumed and
    /// the converted stream is kept queued for a future play() call.
    pub fn pause(&self) {}

    /// Stop and join the background thread returning any errors it encountered. Unlike pause()
    /// this operation is final so the object is consumed.
    pub fn stop(self) -> Result<()> {
        self.pause();
        self.stopped.store(true, Ordering::SeqCst);
        self.thread
            .join()
            .map_err(|e| anyhow!("Audio Player thread failed: {:?}", e))
    }

    fn resampling_loop<R: Read>(
        params: PcmParams,
        mut reader: R,
        stopped: Arc<AtomicBool>,
    ) -> Result<()> {
        let mut buf = vec![0u8; params.bytes_per_frame * 1000];
        while !stopped.load(Ordering::SeqCst) {
            let read = reader.read(&mut buf)?;
            // TODO convert and resample the audio stream, then enqueue for audio mixer
            if read == 0 {
                return Ok(());
            }
        }
        Ok(())
    }
}

/// Continuously obtains sound data from the mixer, converts it to the expected format and sample
/// rates and writes it to the given writer. The background thread will exit if unable to write the
/// converted samples. Unlike the audio player, the recorder is always active during its existence
/// since there are no incoming buffers to queue.
pub struct AudioRecorder {
    thread: JoinHandle<()>,
    stopped: Arc<Mutex<bool>>,
    stop_condvar: Arc<Condvar>,
}

impl AudioRecorder {
    /// Create a new active recorder
    pub fn new<W: Write + Send + 'static>(params: PcmParams, writer: W) -> Self {
        let stopped = Arc::new(Mutex::new(false));
        let stopped_clone = stopped.clone();
        let stop_condvar = Arc::new(Condvar::new());
        let stop_condvar_clone = stop_condvar.clone();
        Self {
            thread: spawn(move || {
                Self::thread_loop(params, writer, stopped_clone, stop_condvar_clone).unwrap()
            }),
            stopped,
            stop_condvar,
        }
    }

    /// Stop and join the background thread returning any errors it encountered.
    pub fn stop(self) -> Result<()> {
        *self.stopped.lock().unwrap() = true;
        self.stop_condvar.notify_one();
        self.thread
            .join()
            .map_err(|e| anyhow!("Audio Recorder thread failed: {:?}", e))
    }

    fn thread_loop<W: Write>(
        params: PcmParams,
        mut writer: W,
        stopped: Arc<Mutex<bool>>,
        stop_condvar: Arc<Condvar>,
    ) -> Result<()> {
        let mut base_time = Instant::now();
        let mut frames = 0u64;
        let frames_per_buffer = params.rate as usize / 100; // 10ms
        let buffer = vec![0u8; params.bytes_per_frame * frames_per_buffer];
        loop {
            frames += frames_per_buffer as u64;
            if frames >= params.rate {
                base_time += Duration::from_secs(frames / params.rate);
                frames %= params.rate;
            }
            let next_instant =
                base_time + Duration::from_nanos(1000_000_000u64 * frames / params.rate);
            {
                let mut stopped_guard = stopped.lock().unwrap();
                if *stopped_guard {
                    break;
                }
                stopped_guard = stop_condvar
                    .wait_timeout(
                        stopped_guard,
                        next_instant.saturating_duration_since(Instant::now()),
                    )
                    .unwrap()
                    .0;
                if *stopped_guard {
                    break;
                }
            }
            let mut written = 0usize;
            while written < buffer.len() {
                let n = writer.write(&buffer[written..])?;
                if n == 0 {
                    return Ok(());
                }
                written += n;
            }
        }
        Ok(())
    }
}
