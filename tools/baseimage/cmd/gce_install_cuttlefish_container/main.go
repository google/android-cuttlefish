// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//	http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package main

import (
	"flag"
	"fmt"
	"log"
	"path/filepath"

	"github.com/google/android-cuttlefish/tools/baseimage/pkg/cli"
	"github.com/google/android-cuttlefish/tools/baseimage/pkg/gce"
	"github.com/google/android-cuttlefish/tools/baseimage/pkg/gce/scripts"
)

// Flags
var (
	project            string
	zone               string
	sshVia             string
	arch               cli.Arch
	sourceImageProject string
	sourceImage        string
	imageName          string
	containerImageSrc  string
	containerImageRef  string
)

func init() {
	flag.StringVar(&project, "project", "", "GCP project whose resources will be used for creating the amended image")
	flag.StringVar(&zone, "zone", "us-central1-a", "GCP zone used for creating relevant resources")
	flag.StringVar(&sshVia, "ssh-via", "external_ip", "how to SSH into the GCE instance: external_ip or internal_ip")
	flag.Var(&arch, "arch", "architecture of GCE image. Supports either x86_64 or arm64")
	flag.StringVar(&sourceImageProject, "source-image-project", "", "Source image GCP project")
	flag.StringVar(&sourceImage, "source-image", "", "Source image name")
	flag.StringVar(&imageName, "image-name", "", "output GCE image name")
	flag.StringVar(&containerImageSrc, "container-image-src", "", "local path to container image")
	flag.StringVar(&containerImageRef, "container-image-ref", "", "docker pull reference (e.g. user/image:tag)")
}

func main() {

	flag.Parse()

	if arch.String() == "" {
		log.Fatal("usage: `-arch` must not be empty")
	}
	if project == "" {
		log.Fatal("usage: `-project` must not be empty")
	}
	if zone == "" {
		log.Fatal("usage: `-zone` must not be empty")
	}
	if sourceImageProject == "" {
		log.Fatal("usage: `-source-image-project` must not be empty")
	}
	if sourceImage == "" {
		log.Fatal("usage: `-source-image` must not be empty")
	}
	if imageName == "" {
		log.Fatal("usage: `-image-name` must not be empty")
	}
	if containerImageSrc != "" && containerImageRef != "" {
		log.Fatal("usage: specify either `-container-image-src` or `-container-image-ref`, not both")
	}
	if containerImageSrc == "" && containerImageRef == "" {
		log.Fatal("usage: either `-container-image-src` or `-container-image-ref` must be specified")
	}

	buildImageOpts := gce.BuildImageOpts{
		Arch:               arch.GceArch(),
		SourceImageProject: sourceImageProject,
		SourceImage:        sourceImage,
		ImageName:          imageName,
		SSHOpts:            gce.SSHOpts{Via: gce.SSHVia(sshVia)},
		ModifyFunc: func(project, zone, insName string, sshOpts gce.SSHOpts) error {
			if err := gce.UploadBashScript(project, zone, insName, "load_cuttlefish_container_image.sh", scripts.LoadCuttlefishContainerImage, sshOpts); err != nil {
				return fmt.Errorf("error uploading bash script: %v", err)
			}
			if containerImageRef != "" {
				return gce.RunCmd(project, zone, insName, "./load_cuttlefish_container_image.sh pull "+containerImageRef, sshOpts)
			}
			dst := "/tmp/" + filepath.Base(containerImageSrc)
			if err := gce.UploadFile(project, zone, insName, containerImageSrc, dst, sshOpts); err != nil {
				return fmt.Errorf("error uploading %s: %v", containerImageSrc, err)
			}
			return gce.RunCmd(project, zone, insName, "./load_cuttlefish_container_image.sh file "+dst, sshOpts)
		},
	}

	h, err := gce.NewGceHelper(project, zone)
	if err != nil {
		log.Fatal(err)
	}
	if err := h.BuildImage(project, zone, buildImageOpts); err != nil {
		log.Fatal(err)
	}
}
