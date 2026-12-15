// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// End-to-end test of the vhost-user video encoder: a synthetic NV12 clip is pushed to the
// guest, encoded through the V4L2 stateful encoder with v4l2-ctl, pulled back and checked to
// be a well-formed H.264 Annex-B stream with one coded picture per input frame.
package main

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/google/android-cuttlefish/e2etests/cvd/common"
)

// Injected at link time via `x_defs` in def.bzl.
var (
	branch string
	target string
)

const (
	mediaArg = "--media=v4l2_video_encoder_libavcodec:encoder=libx264"
	cardName = "video_encoder_libavcodec"

	width      = 640
	height     = 480
	frameCount = 30
	bitrate    = 2_000_000

	guestInput  = "/data/local/tmp/v4l2ctl_encode_in.nv12"
	guestOutput = "/data/local/tmp/v4l2ctl_encode_out.h264"
)

func TestVideoEncoderV4l2CtlEncode(t *testing.T) {
	if branch == "" || target == "" {
		t.Fatalf("branch and target must be set via x_defs in def.bzl (branch=%q, target=%q)", branch, target)
	}

	c := e2etests.TestContext{}
	c.SetUp(t)
	defer c.TearDown()

	if _, err := c.CVDFetch(e2etests.FetchArgs{
		DefaultBuildBranch: branch,
		DefaultBuildTarget: target,
	}); err != nil {
		t.Fatal(err)
	}

	if _, err := c.CVDCreate(e2etests.CreateArgs{
		Args: []string{mediaArg},
	}); err != nil {
		t.Fatal(err)
	}

	if err := c.RunAdbWaitForDevice(); err != nil {
		t.Fatalf("failed to wait for Cuttlefish device to connect to adb: %v", err)
	}

	videoNode, err := findVideoNode(&c, cardName)
	if err != nil {
		t.Fatal(err)
	}
	t.Logf("Found %s device at %s", cardName, videoNode)

	inputPath := filepath.Join(t.TempDir(), "in.nv12")
	if err := os.WriteFile(inputPath, nv12Clip(width, height, frameCount), 0o644); err != nil {
		t.Fatalf("failed to write input clip: %v", err)
	}
	if _, err := c.RunCmd("adb", "push", inputPath, guestInput); err != nil {
		t.Fatalf("failed to push input clip: %v", err)
	}

	if _, err := c.RunCmd("adb", "shell", "su", "0", "v4l2-ctl", "-d", videoNode,
		fmt.Sprintf("--set-fmt-video-out=width=%d,height=%d,pixelformat=NM12", width, height),
		"--set-fmt-video=pixelformat=H264",
		fmt.Sprintf("--set-ctrl=video_bitrate=%d", bitrate),
		"--stream-out-user=4", "--stream-user=4",
		fmt.Sprintf("--stream-count=%d", frameCount),
		fmt.Sprintf("--stream-from=%s", guestInput),
		fmt.Sprintf("--stream-to=%s", guestOutput),
	); err != nil {
		t.Fatalf("v4l2-ctl encode failed: %v", err)
	}

	outputPath := filepath.Join(t.TempDir(), "out.h264")
	if _, err := c.RunCmd("adb", "pull", guestOutput, outputPath); err != nil {
		t.Fatalf("failed to pull encoded stream: %v", err)
	}
	info, err := os.Stat(outputPath)
	if err != nil {
		t.Fatalf("failed to stat encoded stream: %v", err)
	}
	t.Logf("Encoded %d frames into %d bytes", frameCount, info.Size())

	if err := validateH264Stream(&c, outputPath, width, height, frameCount); err != nil {
		t.Fatalf("invalid H.264 stream: %v", err)
	}
	if inputSize := int64(width * height * 3 / 2 * frameCount); info.Size() >= inputSize {
		t.Fatalf("encoded stream (%d bytes) is not smaller than the raw input (%d bytes)", info.Size(), inputSize)
	}
}

// findVideoNode returns the /dev/videoN node whose VIDIOC_QUERYCAP card name contains cardName.
//
// `v4l2-ctl --list-devices` cannot be used for this: it groups devices by bus info, and all
// virtio-media devices share `platform:virtio-media`, so the encoder would be listed under the
// card name of the first camera.
func findVideoNode(c *e2etests.TestContext, cardName string) (string, error) {
	const maxNodes = 16
	for i := 0; i < maxNodes; i++ {
		node := fmt.Sprintf("/dev/video%d", i)
		out, err := c.RunCmd("adb", "shell", "su", "0", "v4l2-ctl", "-d", node, "-D")
		if err != nil {
			// Non-existent node; keep scanning since numbering may have gaps.
			continue
		}
		for _, line := range strings.Split(out.Stdout, "\n") {
			if strings.Contains(line, "Card type") && strings.Contains(line, cardName) {
				return node, nil
			}
		}
	}
	return "", fmt.Errorf("%q device not found among /dev/video0..%d", cardName, maxNodes-1)
}

// nv12Clip renders count frames of a moving gradient in NV12: a full-resolution Y plane
// followed by an interleaved half-resolution CbCr plane. The motion makes inter frames carry
// actual data rather than being skipped.
func nv12Clip(width, height, count int) []byte {
	frameSize := width * height * 3 / 2
	clip := make([]byte, 0, frameSize*count)
	for f := 0; f < count; f++ {
		for y := 0; y < height; y++ {
			for x := 0; x < width; x++ {
				clip = append(clip, byte(x+y+4*f))
			}
		}
		for y := 0; y < height/2; y++ {
			for x := 0; x < width/2; x++ {
				cb := byte(x * 255 / (width / 2))
				cr := byte(y * 255 / (height / 2))
				clip = append(clip, cb, cr)
			}
		}
	}
	return clip
}

// ffprobeOutput is the subset of `ffprobe -of json` output used by validateH264Stream.
type ffprobeOutput struct {
	Streams []struct {
		CodecName string `json:"codec_name"`
		Profile   string `json:"profile"`
		Width     int    `json:"width"`
		Height    int    `json:"height"`
	} `json:"streams"`
	Frames []struct {
		KeyFrame int    `json:"key_frame"`
		PictType string `json:"pict_type"`
	} `json:"frames"`
}

// validateH264Stream decodes the raw H.264 stream at path with ffprobe and checks that it is a
// single width x height H.264 stream of exactly frames decodable pictures, starting with a key
// frame and containing inter frames.
func validateH264Stream(c *e2etests.TestContext, path string, width, height, frames int) error {
	out, err := c.RunCmd("ffprobe", "-v", "error", "-f", "h264",
		"-show_entries", "stream=codec_name,profile,width,height",
		"-show_entries", "frame=key_frame,pict_type",
		"-of", "json", path)
	if err != nil {
		return fmt.Errorf("ffprobe failed: %w", err)
	}
	var probe ffprobeOutput
	if err := json.Unmarshal([]byte(out.Stdout), &probe); err != nil {
		return fmt.Errorf("failed to parse ffprobe output: %w", err)
	}

	if len(probe.Streams) != 1 {
		return fmt.Errorf("got %d streams, want 1", len(probe.Streams))
	}
	stream := probe.Streams[0]
	if stream.CodecName != "h264" {
		return fmt.Errorf("got codec %q, want h264", stream.CodecName)
	}
	if stream.Width != width || stream.Height != height {
		return fmt.Errorf("got %dx%d, want %dx%d", stream.Width, stream.Height, width, height)
	}

	if len(probe.Frames) != frames {
		return fmt.Errorf("decoded %d frames, want %d", len(probe.Frames), frames)
	}
	if probe.Frames[0].KeyFrame != 1 {
		return fmt.Errorf("first frame is not a key frame (%s)", probe.Frames[0].PictType)
	}
	keyFrames := 0
	for _, frame := range probe.Frames {
		keyFrames += frame.KeyFrame
	}
	if keyFrames == frames {
		return fmt.Errorf("all %d frames are key frames, expected inter frames", frames)
	}
	return nil
}
