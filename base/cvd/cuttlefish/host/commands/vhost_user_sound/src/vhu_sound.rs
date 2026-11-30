use std::fs::File;
use std::io::{Error as IoError, ErrorKind as IoErrorKind, Read, Result as IoResult, Write};
use std::sync::{Arc, Mutex};

use anyhow::{bail, Context, Result};
use vhost::vhost_user::message::{
    VhostTransferStateDirection, VhostTransferStatePhase, VhostUserProtocolFeatures,
    VhostUserVirtioFeatures,
};
use vhost_user_backend::{VhostUserBackendMut, VringRwLock, VringState, VringT};
use virtio_bindings::bindings::{
    virtio_config::VIRTIO_F_NOTIFY_ON_EMPTY, virtio_config::VIRTIO_F_VERSION_1,
    virtio_ring::VIRTIO_RING_F_EVENT_IDX,
};
use virtio_queue::QueueOwnedT;
use vm_memory::{GuestAddressSpace, GuestMemoryAtomic, GuestMemoryMmap};
use vmm_sys_util::epoll::EventSet;
use vmm_sys_util::event::{EventConsumer, EventNotifier};
use zerocopy::{FromBytes, IntoBytes};

use crate::mixer::AudioMixer;
use crate::stream::Stream;
use crate::vhu_buffer::{CaptureBuffer, PlaybackBuffer, VhuBuffer, VhuDescriptorChain};
use crate::virtio_snd::{
    VirtioSndChmapInfo, VirtioSndConfig, VirtioSndCtlInfo, VirtioSndHdr, VirtioSndJackInfo,
    VirtioSndJackRemap, VirtioSndPcmHdr, VirtioSndPcmInfo, VirtioSndPcmSetParams,
    VirtioSndQueryInfo, VirtioSndRequest, VirtioSndStatus,
};

const VIRTIO_SOUND_NUM_QUEUES: usize = 4;
const VIRTIO_SOUND_MAX_QUEUE_SIZE: usize = 256;
const FEATURES: u64 = 1 << VIRTIO_F_VERSION_1
    | 1 << VIRTIO_F_NOTIFY_ON_EMPTY
    | 1 << VIRTIO_RING_F_EVENT_IDX
    | VhostUserVirtioFeatures::PROTOCOL_FEATURES.bits();

const CONTROL_QUEUE: u16 = 0;
const EVENT_QUEUE: u16 = 1;
const TX_QUEUE: u16 = 2;
const RX_QUEUE: u16 = 3;

#[derive(Clone)]
pub struct Config {
    pub snd_config: VirtioSndConfig,
    pub jacks: Vec<VirtioSndJackInfo>,
    pub streams: Vec<VirtioSndPcmInfo>,
    pub chmaps: Vec<VirtioSndChmapInfo>,
    pub controls: Vec<VirtioSndCtlInfo>,
}

pub struct VhostUserSound {
    mem: Option<GuestMemoryAtomic<GuestMemoryMmap>>,
    streams: Vec<Arc<Mutex<Stream>>>,
    config: Config,
    event_idx: bool,
}

impl VhostUserSound {
    pub fn new(config: Config, mixer: AudioMixer) -> Self {
        let streams: Vec<_> = config
            .streams
            .iter()
            .map(|info| Arc::new(Mutex::new(Stream::new(*info, mixer.clone()))))
            .collect();
        VhostUserSound {
            mem: None,
            streams,
            config,
            event_idx: false,
        }
    }

    fn handle_info_query(&self, query: &VirtioSndQueryInfo, writer: &mut dyn Write) -> Result<()> {
        let mut idx = query.start_id.get() as usize;
        let mut cnt = query.count.get() as usize;

        let request_code: VirtioSndRequest = query.hdr.code.try_into()?;

        let (obj_cnt, obj_size) = match request_code {
            VirtioSndRequest::JackInfo => (
                self.config.snd_config.jacks.get() as usize,
                std::mem::size_of::<VirtioSndJackInfo>(),
            ),
            VirtioSndRequest::PcmInfo => (
                self.config.snd_config.streams.get() as usize,
                std::mem::size_of::<VirtioSndPcmInfo>(),
            ),
            VirtioSndRequest::ChmapInfo => {
                log::trace!("chmaps info");
                (
                    self.config.snd_config.chmaps.get() as usize,
                    std::mem::size_of::<VirtioSndChmapInfo>(),
                )
            }
            VirtioSndRequest::CtlInfo => (
                self.config.snd_config.controls.get() as usize,
                std::mem::size_of::<VirtioSndCtlInfo>(),
            ),
            _ => {
                bail!("Not an info query code: {:?}", query.hdr.code);
            }
        };

        let status_code = if query.size.get() as usize != obj_size {
            VirtioSndStatus::NotSupp
        } else if idx.saturating_add(cnt) > obj_cnt {
            VirtioSndStatus::BadMsg
        } else {
            VirtioSndStatus::Ok
        };
        let status = VirtioSndHdr {
            code: status_code.into(),
        };
        status
            .write_to_io(&mut *writer)
            .context("Failed to write status to control queue")?;
        if status_code != VirtioSndStatus::Ok {
            return Ok(());
        }

        while cnt > 0 {
            match request_code {
                VirtioSndRequest::JackInfo => {
                    self.config.jacks[idx]
                        .write_to_io(&mut *writer)
                        .context("Failed to write jack info query response")?;
                }
                VirtioSndRequest::PcmInfo => {
                    self.config.streams[idx]
                        .write_to_io(&mut *writer)
                        .context("Failed to write pcm info query response")?;
                }
                VirtioSndRequest::ChmapInfo => {
                    self.config.chmaps[idx]
                        .write_to_io(&mut *writer)
                        .context("Failed to write chmap info query response")?;
                }
                VirtioSndRequest::CtlInfo => {
                    self.config.controls[idx]
                        .write_to_io(&mut *writer)
                        .context("Failed to write control info query response")?;
                }
                _ => {
                    bail!("Not an info query code: {:?}", query.hdr.code);
                }
            }
            idx += 1;
            cnt -= 1;
        }

        Ok(())
    }

    fn handle_pcm_op(
        &self,
        reader: &mut dyn Read,
        writer: &mut dyn Write,
        op: impl FnOnce(&mut Stream) -> Result<VirtioSndStatus>,
    ) -> Result<()> {
        let msg = VirtioSndPcmHdr::read_from_io(reader)?;
        let stream_id = msg.stream_id.get() as usize;
        let code = match self.streams.get(stream_id) {
            Some(stream) => op(&mut *stream.lock().unwrap())?,
            None => VirtioSndStatus::BadMsg,
        };
        let status = VirtioSndHdr { code: code.into() };
        status
            .write_to_io(writer)
            .context("Failed to write status response")?;
        Ok(())
    }

    fn handle_control_queue_evt(&mut self, vring: &VringRwLock) -> Result<()> {
        let Some(atomic_mem) = &self.mem else {
            bail!("Guest memory not available");
        };
        let mut vring_state = vring.get_mut();
        loop {
            if self.event_idx {
                vring_state.disable_notification()?;
            }
            while let Some(avail_desc) = vring_state
                .get_queue_mut()
                .iter(atomic_mem.memory())
                .context("Failed to iterate over control queue descriptors")?
                .next()
            {
                let mut reader = avail_desc
                    .clone()
                    .reader(avail_desc.memory())
                    .context("Failed to create reader from descriptor")?;
                let mut writer = avail_desc
                    .clone()
                    .writer(avail_desc.memory())
                    .context("Failed to create writer from descriptor")?;

                let hdr = VirtioSndHdr::read_from_io(
                    // Use a temporary reader to only peek at the the header, the entire message will
                    // be read with the other reader once its structure is known.
                    &mut avail_desc
                        .clone()
                        .reader(avail_desc.memory())
                        .context("Failed to create reader from descriptor")?,
                )
                .context("Failed to read header from control queue")?;
                log::trace!("hdr.code = {}", hdr.code.get());
                match hdr.code.try_into() {
                    Ok(VirtioSndRequest::JackInfo)
                    | Ok(VirtioSndRequest::PcmInfo)
                    | Ok(VirtioSndRequest::ChmapInfo)
                    | Ok(VirtioSndRequest::CtlInfo) => {
                        log::trace!("info query: {}", hdr.code.get());
                        let info = VirtioSndQueryInfo::read_from_io(&mut reader)?;
                        self.handle_info_query(&info, &mut writer)?;
                    }
                    Ok(VirtioSndRequest::JackRemap) => {
                        log::trace!("jack remap");
                        let _req = VirtioSndJackRemap::read_from_io(&mut reader)?;
                        let status = VirtioSndHdr {
                            code: VirtioSndStatus::NotSupp.into(),
                        };
                        status
                            .write_to_io(&mut writer)
                            .context("Failed to write jack remap status response")?;
                    }
                    Ok(VirtioSndRequest::PcmSetParams) => {
                        log::trace!("set parameters");
                        let params = VirtioSndPcmSetParams::read_from_io(&mut reader)?;
                        let stream_id = params.hdr.stream_id.get() as usize;
                        let code = match self.streams.get(stream_id) {
                            Some(stream) => stream.lock().unwrap().set_parameters(&params)?,
                            None => VirtioSndStatus::BadMsg,
                        };
                        let status = VirtioSndHdr { code: code.into() };
                        status
                            .write_to_io(&mut writer)
                            .context("Failed to write set_parameters status response")?;
                    }
                    Ok(VirtioSndRequest::PcmPrepare) => {
                        log::trace!("pcm prepare");
                        self.handle_pcm_op(&mut reader, &mut writer, Stream::prepare)?;
                    }
                    Ok(VirtioSndRequest::PcmRelease) => {
                        log::trace!("pcm release");
                        self.handle_pcm_op(&mut reader, &mut writer, Stream::release)?;
                    }
                    Ok(VirtioSndRequest::PcmStart) => {
                        log::trace!("pcm start");
                        self.handle_pcm_op(&mut reader, &mut writer, |s| Ok(s.start()))?;
                    }
                    Ok(VirtioSndRequest::PcmStop) => {
                        log::trace!("pcm stop");
                        self.handle_pcm_op(&mut reader, &mut writer, Stream::stop)?;
                    }
                    _ => {
                        log::error!("Unsupported query code: {:?}", hdr.code);
                        let status = VirtioSndHdr {
                            code: VirtioSndStatus::NotSupp.into(),
                        };
                        status
                            .write_to_io(&mut writer)
                            .context("Failed to write status response for unknown command")?;
                    }
                }

                vring_state
                    .add_used(avail_desc.head_index(), writer.bytes_written() as u32)
                    .context("Failed to add descriptor chain to used ring")?;
            }
            self.notify_vring_if_needed(&mut vring_state)?;
            if !self.event_idx || !vring_state.enable_notification()? {
                break;
            }
        }
        Ok(())
    }

    fn handle_event_queue_evt(&mut self, _vring: &VringRwLock) -> Result<()> {
        Ok(())
    }

    fn drain_queue(&mut self, vring: &VringRwLock) -> Result<Vec<VhuDescriptorChain>> {
        let Some(atomic_mem) = &self.mem else {
            bail!("Guest memory not available");
        };
        let mut v = vec![];
        let mut vring_state = vring.get_mut();
        loop {
            if self.event_idx {
                vring_state.disable_notification()?;
            }
            v.extend(
                vring_state
                    .get_queue_mut()
                    .iter(atomic_mem.memory())
                    .context("Failed to iterate over ?X queue descriptors")?,
            );
            if !self.event_idx || !vring_state.enable_notification()? {
                break;
            }
        }
        Ok(v)
    }

    fn handle_tx_queue_evt(&mut self, vring: &VringRwLock) -> Result<()> {
        let descriptor_chains = self.drain_queue(vring)?;
        for desc in descriptor_chains {
            let (stream_id, buffer) = PlaybackBuffer::new(desc, vring.clone())?;
            match self.streams.get(stream_id as usize) {
                Some(stream) => stream.lock().unwrap().push_tx_buffer(buffer)?,
                None => {
                    buffer.finalize(VirtioSndStatus::BadMsg, 0)?.release()?;
                }
            }
        }
        Ok(())
    }

    fn handle_rx_queue_evt(&mut self, vring: &VringRwLock) -> Result<()> {
        let descriptor_chains = self.drain_queue(vring)?;
        for desc in descriptor_chains {
            let (stream_id, buffer) = CaptureBuffer::new(desc, vring.clone())?;
            match self.streams.get(stream_id as usize) {
                Some(stream) => stream.lock().unwrap().push_rx_buffer(buffer)?,
                None => {
                    buffer.finalize(VirtioSndStatus::BadMsg, 0)?.release()?;
                }
            }
        }
        Ok(())
    }

    fn notify_vring_if_needed(&self, vring_state: &mut VringState) -> Result<()> {
        let needs_notification = match vring_state.needs_notification() {
            Ok(v) => v,
            Err(e) => {
                log::error!("Unable to check if vring needs notification: {:?}", e);
                true
            }
        };
        if needs_notification {
            vring_state
                .signal_used_queue()
                .context("Failed to signal virtqueue")?;
        }
        Ok(())
    }
}

impl VhostUserBackendMut for VhostUserSound {
    type Bitmap = ();
    type Vring = VringRwLock;

    fn num_queues(&self) -> usize {
        log::trace!("num_queues");
        VIRTIO_SOUND_NUM_QUEUES
    }

    fn max_queue_size(&self) -> usize {
        log::trace!("max_queue_size");
        VIRTIO_SOUND_MAX_QUEUE_SIZE
    }

    fn features(&self) -> u64 {
        log::trace!("features");
        FEATURES
    }

    fn protocol_features(&self) -> VhostUserProtocolFeatures {
        log::trace!("protocol_features");
        VhostUserProtocolFeatures::CONFIG | VhostUserProtocolFeatures::DEVICE_STATE
    }

    fn set_event_idx(&mut self, enabled: bool) {
        log::trace!("set_event_idx: {}", enabled);
        self.event_idx = enabled;
    }

    fn update_memory(
        &mut self,
        mem: GuestMemoryAtomic<GuestMemoryMmap<Self::Bitmap>>,
    ) -> IoResult<()> {
        log::trace!("update_memory");
        self.mem = Some(mem);
        Ok(())
    }

    fn exit_event(&self, thread_index: usize) -> Option<(EventConsumer, EventNotifier)> {
        log::trace!("exit_event: thread_idx={}", thread_index);
        None
    }

    fn queues_per_thread(&self) -> Vec<u64> {
        vec![0xffff_ffff]
    }

    fn set_device_state_fd(
        &mut self,
        direction: VhostTransferStateDirection,
        _phase: VhostTransferStatePhase,
        _file: File,
    ) -> IoResult<Option<File>> {
        log::trace!("set_device_state_fd: direction={:?}", direction);
        Ok(None)
    }

    fn check_device_state(&self) -> IoResult<()> {
        log::trace!("check_device_state");
        Ok(())
    }

    fn get_config(&self, offset: u32, size: u32) -> Vec<u8> {
        log::trace!("get_config: offset={}, size={}", offset, size);
        let bytes = self.config.snd_config.as_bytes();
        if offset > bytes.len() as u32 || size > bytes.len() as u32 - offset {
            return vec![0u8; 0];
        }
        self.config.snd_config.as_bytes()[offset as usize..(offset + size) as usize].to_vec()
    }

    fn set_config(&mut self, _offset: u32, _buf: &[u8]) -> IoResult<()> {
        Err(IoError::new(
            IoErrorKind::Unsupported,
            "Configuration space is driver read only",
        ))
    }

    fn handle_event(
        &mut self,
        device_event: u16,
        _evset: EventSet,
        vrings: &[Self::Vring],
        _thread_id: usize,
    ) -> IoResult<()> {
        match device_event {
            CONTROL_QUEUE => {
                log::trace!("control queue event");
                self.handle_control_queue_evt(&vrings[CONTROL_QUEUE as usize])
                    .map_err(IoError::other)
            }
            EVENT_QUEUE => {
                log::trace!("event queue event");
                self.handle_event_queue_evt(&vrings[EVENT_QUEUE as usize])
                    .map_err(IoError::other)
            }
            TX_QUEUE => {
                log::trace!("tx queue event");
                self.handle_tx_queue_evt(&vrings[TX_QUEUE as usize])
                    .map_err(IoError::other)
            }
            RX_QUEUE => {
                log::trace!("rx queue event");
                self.handle_rx_queue_evt(&vrings[RX_QUEUE as usize])
                    .map_err(IoError::other)
            }
            _ => Err(IoError::other(format!(
                "Unknown device event: {}",
                device_event
            ))),
        }
    }
}
