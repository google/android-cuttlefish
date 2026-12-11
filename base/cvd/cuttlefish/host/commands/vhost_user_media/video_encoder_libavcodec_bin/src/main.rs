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

//! Cuttlefish V4L2 video encoder device served over vhost-user, backed by the
//! host's libavcodec.

use std::path::PathBuf;

use clap::Parser;
use thiserror::Error;
use video_encoder::{ENCODERS_SUPPORTED, FfmpegEncoder};

/// Name reported to the guest through `VIDIOC_QUERYCAP`.
const CARD_NAME: &str = "video_encoder_libavcodec";

#[derive(Debug, Error)]
enum Error {
    #[error("Could not initialize the encoder: {0}")]
    Encoder(#[from] video_encoder::EncoderError),
    #[error(transparent)]
    Serve(#[from] video_encoder::Error),
}

type Result<T> = std::result::Result<T, Error>;

#[derive(Parser, Debug)]
#[clap(author, version, about, long_about = None)]
struct CmdLineArgs {
    /// Location of vhost-user Unix domain socket.
    #[clap(short, long, value_name = "SOCKET")]
    socket_path: PathBuf,
    /// Log verbosity, one of Off, Error, Warning, Info, Debug, Trace.
    #[clap(short, long, default_value_t = log::LevelFilter::Debug)]
    verbosity: log::LevelFilter,
    /// libavcodec encoder to use.
    #[clap(long, value_name = "ENCODER", value_parser = ENCODERS_SUPPORTED)]
    encoder: String,
}

fn init_logging(verbosity: log::LevelFilter) {
    env_logger::builder()
        .format_timestamp_secs()
        .filter_level(verbosity)
        .init();
}

fn main() -> Result<()> {
    let args = CmdLineArgs::parse();

    init_logging(args.verbosity);

    // Fail early if the installed libavcodec lacks the encoder.
    FfmpegEncoder::new(&args.encoder)?;

    let encoder = args.encoder;

    video_encoder::serve(&args.socket_path, CARD_NAME, move || {
        FfmpegEncoder::new(&encoder).expect("encoder was available at startup")
    })?;

    Ok(())
}
