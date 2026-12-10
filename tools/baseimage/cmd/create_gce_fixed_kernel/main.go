// Copyright (C) 2025 The Android Open Source Project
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
	"regexp"
	"strings"

	"github.com/google/android-cuttlefish/tools/baseimage/pkg/cli"
	"github.com/google/android-cuttlefish/tools/baseimage/pkg/gce"
	"github.com/google/android-cuttlefish/tools/baseimage/pkg/gce/scripts"
)

// Cuttlefish base images are based on debian images.
const debianSourceImageProject = "debian-cloud"

var linuxImageDebRe = regexp.MustCompile(`^linux-image-[0-9]+\.[0-9]+\.[0-9]+[a-z0-9.+-]*$`)

// Flags
var (
	project       string
	zone          string
	arch          cli.Arch
	debianVersion int
	linuxImageDeb string
	imageName     string
)

func init() {
	flag.StringVar(&project, "project", "", "GCP project whose resources will be used for creating the amended image")
	flag.StringVar(&zone, "zone", "us-central1-a", "GCP zone used for creating relevant resources")
	flag.Var(&arch, "arch", "architecture of GCE image. Supports either x86_64 or arm64")
	flag.IntVar(&debianVersion, "debian-version", 13, "Debian version: https://www.debian.org/releases")
	flag.StringVar(&linuxImageDeb, "linux-image-deb", "", "linux-image-* package name. E.g. linux-image-6.1.0-40-cloud-amd64. Defaults to the newest kernel, backports included, that the NVIDIA driver builds against")
	flag.StringVar(&imageName, "image-name", "", "output GCE image name")
}

func validateLinuxImageDeb(pkg string, targetArch gce.Arch) error {
	if !linuxImageDebRe.MatchString(pkg) {
		return fmt.Errorf("invalid `-linux-image-deb` %q: expected a concrete kernel package like linux-image-6.12.118+deb13-cloud-amd64", pkg)
	}
	var wantSuffix string
	switch targetArch {
	case gce.ArchX86:
		wantSuffix = "-amd64"
	case gce.ArchArm:
		wantSuffix = "-arm64"
	default:
		return fmt.Errorf("unsupported arch: %v", targetArch)
	}
	if !strings.HasSuffix(pkg, wantSuffix) {
		return fmt.Errorf("`-linux-image-deb` %q must end with %q", pkg, wantSuffix)
	}
	return nil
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
	if imageName == "" {
		log.Fatal("usage: `-image-name` must not be empty")
	}

	sourceImageFamily, err := gce.DebianImageFamily(debianVersion, arch.GceArch())
	if err != nil {
		log.Fatal(err)
	}
	if linuxImageDeb != "" {
		if err := validateLinuxImageDeb(linuxImageDeb, arch.GceArch()); err != nil {
			log.Fatal(err)
		}
	}

	h, err := gce.NewGceHelper(project, zone)
	if err != nil {
		log.Fatal(err)
	}

	srcImg, err := h.ImageFromFamily(debianSourceImageProject, sourceImageFamily)
	if err != nil {
		log.Fatalf("looking up image family %q in project %q: %v", sourceImageFamily, debianSourceImageProject, err)
	}
	log.Printf("resolved source image: %s/%s (family %s)", debianSourceImageProject, srcImg.Name, sourceImageFamily)

	if exists, err := h.ImageExists(project, imageName); err != nil || exists {
		if err != nil {
			log.Fatal(err)
		}
		log.Fatalf("image %q already exists in project %q", imageName, project)
	}

	buildImageOpts := gce.BuildImageOpts{
		Arch:               arch.GceArch(),
		SourceImageProject: debianSourceImageProject,
		SourceImage:        srcImg.Name,
		ImageName:          imageName,
		SSHOpts:            gce.SSHOpts{Via: gce.SSHViaExternalIP},
		ModifyFunc: func(project, zone, insName string, sshOpts gce.SSHOpts) error {
			if linuxImageDeb == "" {
				if err := gce.UploadBashScript(project, zone, insName, "install_nvidia.sh", scripts.InstallNvidia, sshOpts); err != nil {
					return fmt.Errorf("error uploading script: %v", err)
				}
				if err := gce.UploadBashScript(project, zone, insName, "select_default_kernel.sh", scripts.SelectDefaultKernel, sshOpts); err != nil {
					return fmt.Errorf("error uploading script: %v", err)
				}
			}
			if err := gce.UploadBashScript(project, zone, insName, "install_kernel_main.sh", scripts.InstallKernelMain, sshOpts); err != nil {
				return fmt.Errorf("error uploading script: %v", err)
			}
			return gce.RunCmd(project, zone, insName, "./install_kernel_main.sh "+linuxImageDeb, sshOpts)
		},
	}

	if err := h.BuildImage(project, zone, buildImageOpts); err != nil {
		log.Fatal(err)
	}
}
