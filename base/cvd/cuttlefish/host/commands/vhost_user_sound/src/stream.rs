use std::io::{Error as IoError, Read, Result as IoResult, Write};
use std::sync::Arc;
use std::thread::{spawn, JoinHandle};
use std::time::{Duration, Instant};

use anyhow::{anyhow, Context, Result};

use crate::mixer::{AudioMixer, AudioPlayer, AudioRecorder, PcmParams};
use crate::pausable_channel::PausableChannel;
use crate::vhu_buffer::{finalize_and_release_all, CaptureBuffer, PlaybackBuffer, VhuBuffer};
use crate::virtio_snd::{
    validate_pcm_parameters, VirtioSndDirection, VirtioSndPcmInfo, VirtioSndPcmSetParams,
    VirtioSndStatus,
};

pub struct Stream {
    state: State,
    params: PcmParams,
    io: Box<dyn StreamIo>,
    pub config: VirtioSndPcmInfo,
}

impl Stream {
    pub fn new(config: VirtioSndPcmInfo, mixer: AudioMixer) -> Self {
        Self {
            state: State::New,
            params: PcmParams::default(),
            // Unwrap is ok because these configs are read from cli args and are already validated.
            io: match VirtioSndDirection::try_from(config.direction).unwrap() {
                VirtioSndDirection::Output => Box::new(OutputStreamIo::new(mixer)),
                VirtioSndDirection::Input => Box::new(InputStreamIo::new(mixer)),
            },
            config,
        }
    }

    pub fn set_parameters(&mut self, params: &VirtioSndPcmSetParams) -> Result<VirtioSndStatus> {
        if !self.check_state(
            "SET_PARAMS",
            &[State::New, State::Released, State::Prepared],
        ) {
            return Ok(VirtioSndStatus::BadMsg);
        }

        if let Err(e) =
            validate_pcm_parameters(params, &self.config).context("Unsupported PCM parameters")
        {
            log::warn!("Driver set invalid parameters: {:?}", e);
            return Ok(VirtioSndStatus::NotSupp);
        }
        self.params = match PcmParams::try_from(params) {
            Ok(p) => p,
            Err(e) => {
                log::error!("Invalid PCM params received: {:?}. {:?}", params, e);
                return Ok(VirtioSndStatus::BadMsg);
            }
        };

        self.state = State::Released;
        self.io.release()?;

        Ok(VirtioSndStatus::Ok)
    }

    pub fn prepare(&mut self) -> Result<VirtioSndStatus> {
        if !self.check_state("PREPARE", &[State::Released, State::Prepared]) {
            return Ok(VirtioSndStatus::BadMsg);
        }

        self.state = State::Prepared;
        self.io.prepare(self.params)?;

        Ok(VirtioSndStatus::Ok)
    }

    pub fn start(&mut self) -> VirtioSndStatus {
        if !self.check_state("START", &[State::Prepared, State::Stopped]) {
            return VirtioSndStatus::BadMsg;
        }

        self.state = State::Started;
        self.io.start(self.params);

        VirtioSndStatus::Ok
    }

    pub fn stop(&mut self) -> Result<VirtioSndStatus> {
        if !self.check_state("STOP", &[State::Started]) {
            return Ok(VirtioSndStatus::BadMsg);
        }

        self.state = State::Stopped;
        self.io.stop()?;

        Ok(VirtioSndStatus::Ok)
    }

    pub fn release(&mut self) -> Result<VirtioSndStatus> {
        if !self.check_state("RELEASE", &[State::Stopped, State::Prepared]) {
            return Ok(VirtioSndStatus::BadMsg);
        }

        self.state = State::Released;
        self.io.release()?;

        Ok(VirtioSndStatus::Ok)
    }

    pub fn push_tx_buffer(&self, buffer: PlaybackBuffer) -> Result<()> {
        match self.on_buffer(&buffer)? {
            VirtioSndStatus::Ok => {}
            status => {
                buffer.finalize(status, 0)?.release()?;
                return Ok(());
            }
        }
        self.io.push_tx_buffer(buffer)
    }

    pub fn push_rx_buffer(&self, buffer: CaptureBuffer) -> Result<()> {
        match self.on_buffer(&buffer)? {
            VirtioSndStatus::Ok => {}
            status => {
                buffer.finalize(status, 0)?.release()?;
                return Ok(());
            }
        }
        self.io.push_rx_buffer(buffer)
    }

    fn on_buffer<T: VhuBuffer>(&self, buffer: &T) -> Result<VirtioSndStatus> {
        if !self.check_state(
            "PCM Buffer",
            &[State::Prepared, State::Started, State::Stopped],
        ) {
            return Ok(VirtioSndStatus::IoErr);
        }

        if buffer.len() == 0 {
            log::error!("Received zero length buffer");
            return Ok(VirtioSndStatus::BadMsg);
        }

        if buffer.len() % self.params.bytes_per_frame != 0 {
            log::error!("Buffer size is not a multiple of frame size");
            return Ok(VirtioSndStatus::BadMsg);
        }

        Ok(VirtioSndStatus::Ok)
    }

    fn check_state(&self, op: &str, allowed: &[State]) -> bool {
        if !allowed.contains(&self.state) {
            log::error!(
                "{} received while in incompatible state: {:?}",
                op,
                self.state
            );
            return false;
        }
        true
    }
}

#[derive(Debug, PartialEq, Eq)]
enum State {
    // Initial stream state. Driver hasn't set parameters yet.
    // Valid transitions: set_parameters.
    New,
    // Driver has set parameters at some point in the past, but the stream isn't ready to accept
    // buffers yet.
    // Valid transitions: set_parameters, prepare.
    Released,
    // The stream parameters have been set and internal buffers have been allocated, but the stream
    // hasn't started playing or capturing audio yet. Buffers may be accepted for prebuffering.
    // Valid transitions: set_parameters, start, prepare, release.
    Prepared,
    // The stream is actively playing or capturing audio.
    // Valid transitions: stop.
    Started,
    // Practically the same as Prepared, but the stream was playing at some point before and it's
    // parameters can't be changed without releasing first. Buffers are still accepted for
    // prebuffering.
    // Valid transitions: start, release.
    Stopped,
}

// Common interface to the IO operations of Output and Input streams.
// Operations would typically be called in this order:
// - prepare
// - start
// - stop
// - release
// push_xx_buffer can be called at any time between prepare and release.
// prepare and release are idempotent: Preparing a prepared stream releases it first while
// releasing a released stream is a no-op.
// Stop can only be called on a started stream and started only on a prepared stream (stopping a
// stream leaves it prepared).
// Implementations support only one of the push_xx_buffer methods, finalizing the buffer with
// BadMsg on the other one.
trait StreamIo: Send {
    fn prepare(&mut self, params: PcmParams) -> Result<()>;
    fn start(&mut self, params: PcmParams);
    fn stop(&mut self) -> Result<()>;
    fn release(&mut self) -> Result<()>;
    fn push_tx_buffer(&self, buffer: PlaybackBuffer) -> Result<()>;
    fn push_rx_buffer(&self, buffer: CaptureBuffer) -> Result<()>;
}

struct OutputStreamIo {
    // Buffers pushed by the driver, input to the resampler thread.
    resampler_channel: Arc<PausableChannel<PlaybackBuffer>>,
    // Buffers already resampled and reformatted, input to the ticker thread.
    completed_channel: Arc<PausableChannel<PlaybackBuffer>>,
    // The completion of a buffer is interpreted as an elapsed period notification in the
    // virtio-sound protocol. The ticker thread waits until the period end before returning the
    // buffer to the driver. This thread is only started when the stream is started so no buffers
    // are returned to driver before that. This also prevents the resampler output channel from
    // growing indefinitely because the driver has a limited number of buffers and won't push new
    // ones until this thread releases them.
    ticker_thread: Option<JoinHandle<()>>,
    mixer: AudioMixer,
    player: Option<AudioPlayer>,
}

impl StreamIo for OutputStreamIo {
    fn prepare(&mut self, params: PcmParams) -> Result<()> {
        if self.ticker_thread.is_some() {
            unreachable!("The stream state machine doesn't allow preparing while started");
        }
        self.release()?;
        let completed_channel = self.completed_channel.clone();
        let resampler_channel = self.resampler_channel.clone();
        // Activate the channel before creating the player or its background thread will exit
        // prematurely.
        self.resampler_channel.activate();
        let player = self.mixer.new_player(
            params,
            StreamReader {
                in_channel: resampler_channel,
                out_channel: completed_channel,
                current_buffer: None,
            },
        );
        self.player = Some(player);

        Ok(())
    }

    fn release(&mut self) -> Result<()> {
        if self.ticker_thread.is_some() {
            unreachable!("The stream state machine doesn't allow releasing while started");
        }
        let Some(player) = self.player.take() else {
            return Ok(());
        };

        self.resampler_channel.pause();
        // Release the player before draining the channels.
        player.stop()?;
        let mut buffers = self.resampler_channel.drain();
        buffers.extend(self.completed_channel.drain());

        finalize_and_release_all(buffers)?;

        Ok(())
    }

    fn start(&mut self, params: PcmParams) {
        let Some(player) = &self.player else {
            unreachable!("The stream state machine doesn't allow starting before preparing");
        };
        player.play();
        let completed_channel = self.completed_channel.clone();
        completed_channel.activate();
        self.ticker_thread = Some(spawn(move || {
            Self::ticker_loop(params, completed_channel).unwrap()
        }));
    }

    fn stop(&mut self) -> Result<()> {
        let Some(thread) = self.ticker_thread.take() else {
            unreachable!("The stream state machine doesn't allow stopping without starting");
        };
        let Some(player) = &self.player else {
            unreachable!("The stream state machine doesn't allow stopping without preparing");
        };
        player.pause();
        self.completed_channel.pause();
        thread
            .join()
            .map_err(|e| anyhow!("Ticker thread failed: {:?}", e))
    }

    fn push_tx_buffer(&self, buffer: PlaybackBuffer) -> Result<()> {
        self.resampler_channel.send(buffer);
        Ok(())
    }

    fn push_rx_buffer(&self, buffer: CaptureBuffer) -> Result<()> {
        log::error!("Received RX buffer on output stream");
        buffer.finalize(VirtioSndStatus::BadMsg, 0)?.release()
    }
}

impl Drop for OutputStreamIo {
    fn drop(&mut self) {
        self.resampler_channel.pause();
        self.completed_channel.pause();
        if let Some(Err(e)) = self.player.take().map(|p| p.stop()) {
            log::error!("Error on player stop: {:?}", e);
        }
        if let Some(thread) = self.ticker_thread.take() {
            let _ = thread.join();
        }
    }
}

impl OutputStreamIo {
    fn new(mixer: AudioMixer) -> Self {
        Self {
            resampler_channel: Arc::new(PausableChannel::new()),
            completed_channel: Arc::new(PausableChannel::new()),
            ticker_thread: None,
            mixer,
            player: None,
        }
    }

    fn ticker_loop(params: PcmParams, channel: Arc<PausableChannel<PlaybackBuffer>>) -> Result<()> {
        let mut base_time = Instant::now();
        let mut frames = 0u64;
        loop {
            let Some(buffer) = channel.recv_after(|buffer| {
                frames += buffer.len() as u64 / params.bytes_per_frame as u64;
                if frames >= params.rate {
                    // Advance the base time every time a whole number of seconds passes to prevent
                    // overflow in the converstion to nanoseconds below.
                    base_time += Duration::from_secs(frames / params.rate);
                    frames %= params.rate;
                }
                base_time + Duration::from_nanos((1000_000_000u64 * frames) / params.rate)
            }) else {
                return Ok(());
            };

            buffer
                .finalize_ok(0)?
                .release()
                .context("Failed to finalize and return buffer")?;
        }
    }
}

struct StreamReader {
    in_channel: Arc<PausableChannel<PlaybackBuffer>>,
    out_channel: Arc<PausableChannel<PlaybackBuffer>>,
    current_buffer: Option<(PlaybackBuffer, usize)>,
}

impl Read for StreamReader {
    fn read(&mut self, buffer: &mut [u8]) -> IoResult<usize> {
        let (mut vhu_buffer, mut pos) = match self.current_buffer.take() {
            Some((b, p)) => (b, p),
            None => {
                let Some(b) = self.in_channel.recv() else {
                    return Ok(0);
                };
                (b, 0)
            }
        };

        let read = vhu_buffer.read(buffer)?;
        pos += read;
        if pos < vhu_buffer.len() {
            self.current_buffer = Some((vhu_buffer, pos));
        } else {
            self.out_channel.send(vhu_buffer);
        }
        Ok(read)
    }
}

struct InputStreamIo {
    channel: Arc<PausableChannel<CaptureBuffer>>,
    mixer: AudioMixer,
    recorder: Option<AudioRecorder>,
}

impl StreamIo for InputStreamIo {
    fn prepare(&mut self, _params: PcmParams) -> Result<()> {
        self.release()
    }

    fn release(&mut self) -> Result<()> {
        if self.recorder.is_some() {
            unreachable!("The stream state machine doesn't allow releasing while started");
        }
        finalize_and_release_all(self.channel.drain())?;
        Ok(())
    }

    fn start(&mut self, params: PcmParams) {
        let channel = self.channel.clone();
        channel.activate();
        let recorder = self.mixer.new_recorder(
            params,
            StreamWriter {
                channel,
                current_buffer: None,
            },
        );
        self.recorder = Some(recorder);
    }

    fn stop(&mut self) -> Result<()> {
        let Some(recorder) = self.recorder.take() else {
            unreachable!("The stream state machine doesn't allow stopping unless already started");
        };

        self.channel.pause();
        recorder.stop()
    }

    fn push_tx_buffer(&self, buffer: PlaybackBuffer) -> Result<()> {
        log::error!("Received TX buffer on input stream");
        buffer.finalize(VirtioSndStatus::BadMsg, 0)?.release()
    }

    fn push_rx_buffer(&self, buffer: CaptureBuffer) -> Result<()> {
        self.channel.send(buffer);
        Ok(())
    }
}

impl Drop for InputStreamIo {
    fn drop(&mut self) {
        self.channel.pause();
        if let Some(Err(e)) = self.recorder.take().map(|r| r.stop()) {
            log::error!("Error on recorder stop: {:?}", e);
        }
    }
}

impl InputStreamIo {
    fn new(mixer: AudioMixer) -> Self {
        Self {
            channel: Arc::new(PausableChannel::new()),
            mixer,
            recorder: None,
        }
    }
}

struct StreamWriter {
    channel: Arc<PausableChannel<CaptureBuffer>>,
    current_buffer: Option<(CaptureBuffer, usize)>,
}

impl Write for StreamWriter {
    fn write(&mut self, buffer: &[u8]) -> IoResult<usize> {
        let (mut vhu_buffer, mut pos) = match self.current_buffer.take() {
            Some((b, p)) => (b, p),
            None => {
                let Some(b) = self.channel.recv() else {
                    return Ok(0);
                };
                (b, 0)
            }
        };

        let written = vhu_buffer.write(buffer)?;
        pos += written;
        if pos < vhu_buffer.len() {
            self.current_buffer = Some((vhu_buffer, pos));
        } else {
            vhu_buffer
                .finalize_ok(0)
                .map_err(IoError::other)?
                .release()
                .map_err(IoError::other)?;
        }
        Ok(written)
    }

    fn flush(&mut self) -> IoResult<()> {
        Ok(())
    }
}
