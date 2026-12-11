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

use log::error;
use virtio_media::ioctl::IoctlResult;
use virtio_media::protocol::SgEntry;
use vm_memory::{Bytes, GuestAddress, GuestMemoryLoadGuard, GuestMemoryMmap};

/// Reads memory laid out as scatter-gather list.
pub trait SgListReader: Send {
    /// Copies `to.len()` bytes of `from`, starting at byte `offset`, into `to`.
    fn read(&self, from: &[SgEntry], offset: usize, to: &mut [u8]) -> IoctlResult<()>;
}

/// Writes to memory laid out as a scatter-gather list.
pub trait SgListWriter: Send {
    /// Writes `from` across `to`, in order.
    fn write(&self, from: &[u8], to: &[SgEntry]) -> IoctlResult<()>;
}

impl SgListReader for GuestMemoryLoadGuard<GuestMemoryMmap> {
    fn read(&self, from: &[SgEntry], offset: usize, to: &mut [u8]) -> IoctlResult<()> {
        let range = offset..offset.checked_add(to.len()).ok_or(libc::EINVAL)?;
        if sg_list_len(from) < range.end {
            error!(
                "USERPTR buffer of {} bytes too small for bytes {range:?}",
                sg_list_len(from)
            );
            return Err(libc::EINVAL);
        }
        let mut entry_start = 0;
        let mut pos = 0;
        for entry in from {
            let entry_end = entry_start + entry.len as usize;
            let start = entry_start.max(range.start);
            let end = entry_end.min(range.end);
            if start < end {
                let addr = GuestAddress(entry.start + (start - entry_start) as u64);
                self.read_slice(&mut to[pos..pos + (end - start)], addr)
                    .map_err(|e| {
                        error!("reading guest memory at {:#x}: {e}", addr.0);
                        libc::EFAULT
                    })?;
                pos += end - start;
            }
            if entry_end >= range.end {
                break;
            }
            entry_start = entry_end;
        }
        Ok(())
    }
}

impl SgListWriter for GuestMemoryLoadGuard<GuestMemoryMmap> {
    fn write(&self, from: &[u8], to: &[SgEntry]) -> IoctlResult<()> {
        let mut pos = 0;
        for entry in to {
            if pos >= from.len() {
                break;
            }
            let len = (entry.len as usize).min(from.len() - pos);
            self.write_slice(&from[pos..pos + len], GuestAddress(entry.start))
                .map_err(|e| {
                    error!("writing guest memory at {:#x}: {e}", entry.start);
                    libc::EFAULT
                })?;
            pos += len;
        }
        if pos < from.len() {
            error!(
                "USERPTR buffer of {} bytes too small for {} bytes",
                sg_list_len(to),
                from.len()
            );
            return Err(libc::EINVAL);
        }
        Ok(())
    }
}

fn sg_list_len(sg_list: &[SgEntry]) -> usize {
    sg_list.iter().map(|e| e.len as usize).sum()
}

pub struct PlaneMemory {
    pub sg_list: Vec<SgEntry>,
}

impl PlaneMemory {
    /// Size of the plane memory in bytes.
    pub fn len(&self) -> usize {
        sg_list_len(&self.sg_list)
    }

    /// Copies `to.len()` bytes of the plane, starting at byte `offset`, into `to`.
    pub fn read(
        &self,
        guest_mem: &dyn SgListReader,
        offset: usize,
        to: &mut [u8],
    ) -> IoctlResult<()> {
        guest_mem.read(&self.sg_list, offset, to)
    }

    pub fn write(&mut self, guest_mem: &dyn SgListWriter, data: &[u8]) -> IoctlResult<()> {
        guest_mem.write(data, &self.sg_list)
    }
}
