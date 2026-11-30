//! vhost-user sound device

mod convert;
mod loader;
mod mixer;
mod pausable_channel;
mod stream;
mod vhu_buffer;
mod vhu_sound;
mod virtio_snd;

use std::os::unix::net::UnixListener;
use std::str::FromStr;
use std::sync::{Arc, Mutex};

use anyhow::{anyhow, bail, Context, Result};
use clap::Parser;
use command_fds::inherited::{init_inherited_fds, take_fd_ownership};
use log::LevelFilter;
use vhost::vhost_user::{Error as VError, Listener};
use vhost_user_backend::{Error as VHUError, VhostUserDaemon};
use vm_memory::{GuestMemoryAtomic, GuestMemoryMmap};

use crate::loader::{load_config, new_audio_mixer};
use crate::vhu_sound::VhostUserSound;

/// Vhost-user sound server arguments.
#[derive(Parser, Debug)]
#[command(about = None, long_about = None)]
struct Args {
    /// Log verbosity, one of Off, Error, Warning, Info, Debug, Trace.
    #[arg(short, long, default_value_t = String::from("Debug") )]
    verbosity: String,
    /// File descriptor for the vhost user backend unix socket.
    #[arg(short, long, required = true)]
    socket_fd: i32,
    /// File descriptor for the unix socket audio clients will connect to.
    #[arg(long, default_value_t = -1i32)]
    server_fd: i32,
}

fn init_logging(verbosity: &str) -> Result<()> {
    env_logger::builder()
        .format_timestamp_secs()
        .filter_level(
            LevelFilter::from_str(verbosity)
                .with_context(|| format!("Invalid log level: {}", verbosity))?,
        )
        .init();
    Ok(())
}

fn main() -> Result<()> {
    // SAFETY: First thing after main
    unsafe {
        init_inherited_fds().context("Failed to take ownership of process' file descriptors")?
    };
    let args = Args::parse();
    init_logging(&args.verbosity)?;

    let socket_fd = if args.socket_fd < 0 {
        UnixListener::bind("/tmp/vhu_snd.sock")?
    } else {
        UnixListener::from(
            take_fd_ownership(args.socket_fd).context("Failed to take ownership of socket fd")?,
        )
    };

    if args.server_fd >= 0 {
        let _server_fd =
            take_fd_ownership(args.server_fd).context("Failed to take ownership of server fd")?;
    }

    let config = load_config()?;
    let audio_mixer = new_audio_mixer()?;

    let mut listener = Listener::from(socket_fd);
    loop {
        let mut daemon = VhostUserDaemon::new(
            "vhost-user-sound".to_string(),
            Arc::new(Mutex::new(VhostUserSound::new(
                config.clone(),
                audio_mixer.clone(),
            ))),
            GuestMemoryAtomic::new(GuestMemoryMmap::new()),
        )
        .map_err(|e| anyhow!("Failed to create vhost user daemon: {:?}", e))?;

        log::info!("Created vhost-user daemon");
        daemon
            .start(&mut listener)
            .map_err(|e| anyhow!("Failed to start vhost-user daemon: {:?}", e))?;
        log::info!("Accepted connection in vhost-user daemon");
        match daemon.wait() {
            Err(VHUError::HandleRequest(VError::Disconnected)) => {
                log::info!("Frontend disconnected");
            }
            Err(e) => {
                bail!("Daemon exited with error: {:?}", e);
            }
            Ok(()) => {
                log::info!("Daemon exited");
            }
        }
    }
}
