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

package gce

import (
	"context"
	"errors"
	"fmt"
	"log"
	"net/http"
	"os/exec"
	"path"
	"strings"
	"time"

	"github.com/google/android-cuttlefish/tools/baseimage/pkg/gce/scripts"
	"google.golang.org/api/compute/v1"
	"google.golang.org/api/googleapi"
)

type Arch int

const (
	ArchUnknown Arch = iota
	ArchX86
	ArchArm
)

type GceHelper struct {
	Service *compute.Service
	Project string
	Zone    string
}

func NewGceHelper(project, zone string) (*GceHelper, error) {
	service, err := compute.NewService(context.TODO())
	if err != nil {
		return nil, fmt.Errorf("failed to create service: %w", err)
	}
	return &GceHelper{
		Service: service,
		Project: project,
		Zone:    zone,
	}, nil
}

type CreateDiskOpts struct {
	SizeGb int64
	Type   string
}

func (h *GceHelper) CreateDisk(sourceImageProject, sourceImage, name string, opts CreateDiskOpts) (*compute.Disk, error) {
	payload := &compute.Disk{
		Name:        name,
		SourceImage: fmt.Sprintf("projects/%s/global/images/%s", sourceImageProject, sourceImage),
		SizeGb:      opts.SizeGb,
	}
	if opts.Type != "" {
		payload.Type = opts.Type
	}
	op, err := h.Service.Disks.Insert(h.Project, h.Zone, payload).Do()
	if err != nil {
		return nil, err
	}
	if err := h.waitForOperation(op); err != nil {
		return nil, err
	}
	return payload, nil
}

func (h *GceHelper) DeleteDisk(name string) error {
	op, err := h.Service.Disks.Delete(h.Project, h.Zone, name).Do()
	if err != nil {
		return err
	}
	return h.waitForOperation(op)
}

func (h *GceHelper) AttachDisk(ins, disk string) error {
	attachedDisk := &compute.AttachedDisk{
		Source:     fmt.Sprintf("projects/%s/zones/%s/disks/%s", h.Project, h.Zone, disk),
		DeviceName: disk,
	}
	op, err := h.Service.Instances.AttachDisk(h.Project, h.Zone, ins, attachedDisk).Do()
	if err != nil {
		return err
	}
	return h.waitForOperation(op)
}

func (h *GceHelper) DetachDisk(ins, disk string) error {
	op, err := h.Service.Instances.DetachDisk(h.Project, h.Zone, ins, disk).Do()
	if err != nil {
		return err
	}
	return h.waitForOperation(op)
}

func (h *GceHelper) CreateInstance(name string, arch Arch) (*compute.Instance, error) {
	var machineTypes []string
	switch arch {
	case ArchX86:
		machineTypes = []string{"n1-standard-16"}
	case ArchArm:
		machineTypes = []string{"t2a-standard-16", "c4a-standard-16"}
	default:
		return nil, errors.New("unsupported arch")
	}
	sourceImageFamily, err := DebianImageFamily(13, arch)
	if err != nil {
		return nil, err
	}

	payload := &compute.Instance{
		Name:        name,
		MachineType: "",
		Disks: []*compute.AttachedDisk{
			{
				InitializeParams: &compute.AttachedDiskInitializeParams{
					SourceImage: fmt.Sprintf("projects/debian-cloud/global/images/family/%s", sourceImageFamily),
				},
				Boot:       true,
				AutoDelete: true,
			},
		},
		NetworkInterfaces: []*compute.NetworkInterface{
			{
				AccessConfigs: []*compute.AccessConfig{
					{
						Name: "External NAT",
						Type: "ONE_TO_ONE_NAT",
					},
				},
			},
		},
	}

	var lastErr error
	for _, mt := range machineTypes {
		payload.MachineType = fmt.Sprintf("zones/%s/machineTypes/%s", h.Zone, mt)

		op, err := h.Service.Instances.Insert(h.Project, h.Zone, payload).Do()
		if err != nil {
			return nil, err
		}

		if err := h.waitForOperation(op); err != nil {
			lastErr = err
			if isStockoutError(err) {
				log.Printf("stockout detected for machine type %s when creating instance %s", mt, name)
				continue
			}
			return nil, err
		}

		return payload, nil
	}

	return nil, lastErr
}

func (h *GceHelper) CreateInstanceToValidateImage(name, imageProject, image string) (*compute.Instance, error) {
	payload := &compute.Instance{
		Name:           name,
		MachineType:    fmt.Sprintf("zones/%s/machineTypes/%s", h.Zone, "n1-standard-16"),
		MinCpuPlatform: "Intel Haswell",
		AdvancedMachineFeatures: &compute.AdvancedMachineFeatures{
			EnableNestedVirtualization: true,
		},
		Disks: []*compute.AttachedDisk{
			{
				InitializeParams: &compute.AttachedDiskInitializeParams{
					SourceImage: fmt.Sprintf("projects/%s/global/images/%s", imageProject, image),
				},
				Boot:       true,
				AutoDelete: true,
				DiskSizeGb: 200,
			},
		},
		NetworkInterfaces: []*compute.NetworkInterface{
			{
				AccessConfigs: []*compute.AccessConfig{
					{
						Name: "External NAT",
						Type: "ONE_TO_ONE_NAT",
					},
				},
			},
		},
		GuestAccelerators: []*compute.AcceleratorConfig{
			{
				AcceleratorCount: 1,
				AcceleratorType:  fmt.Sprintf("zones/%s/acceleratorTypes/nvidia-tesla-p100-vws", h.Zone),
			},
		},
		Scheduling: &compute.Scheduling{
			OnHostMaintenance: "TERMINATE",
		},
	}
	op, err := h.Service.Instances.Insert(h.Project, h.Zone, payload).Do()
	if err != nil {
		return nil, err

	}
	if err := h.waitForOperation(op); err != nil {
		return nil, err
	}
	return payload, nil
}

func (h *GceHelper) StopInstance(name string) error {
	op, err := h.Service.Instances.Stop(h.Project, h.Zone, name).Do()
	if err != nil {
		return err
	}
	return h.waitForOperation(op)
}

func (h *GceHelper) DeleteInstance(name string) error {
	op, err := h.Service.Instances.Delete(h.Project, h.Zone, name).Do()
	if err != nil {
		return err
	}
	return h.waitForOperation(op)
}

func (h *GceHelper) CreateImage(ins, disk, name string) error {
	payload := &compute.Image{
		Name:       name,
		SourceDisk: fmt.Sprintf("projects/%s/zones/%s/disks/%s", h.Project, h.Zone, disk),
		Licenses:   []string{"https://www.googleapis.com/compute/v1/projects/vm-options/global/licenses/enable-vmx"},
	}
	op, err := h.Service.Images.Insert(h.Project, payload).Do()
	if err != nil {
		return err
	}
	return h.waitForGlobalOperation(op)
}

func (h *GceHelper) ImageFromFamily(project, family string) (*compute.Image, error) {
	return h.Service.Images.GetFromFamily(project, family).Do()
}

// DebianImageFamily returns the GCE debian-cloud image family name for a
// Debian major version and architecture (e.g. "debian-13", "debian-13-arm64").
func DebianImageFamily(version int, arch Arch) (string, error) {
	if version != 12 && version != 13 {
		return "", fmt.Errorf("unsupported Debian version: %d (supported: 12, 13)", version)
	}
	switch arch {
	case ArchX86:
		return fmt.Sprintf("debian-%d", version), nil
	case ArchArm:
		return fmt.Sprintf("debian-%d-arm64", version), nil
	default:
		return "", fmt.Errorf("unsupported arch: %v", arch)
	}
}

func (h *GceHelper) ImageExists(project, name string) (bool, error) {
	_, err := h.Service.Images.Get(project, name).Do()
	if err != nil {
		var apiErr *googleapi.Error
		if errors.As(err, &apiErr) && apiErr.Code == http.StatusNotFound {
			return false, nil
		}
		return false, err
	}
	return true, nil
}

func (h *GceHelper) DiskExists(project, zone, name string) (bool, error) {
	_, err := h.Service.Disks.Get(project, zone, name).Do()
	if err != nil {
		var apiErr *googleapi.Error
		if errors.As(err, &apiErr) && apiErr.Code == http.StatusNotFound {
			return false, nil
		}
		return false, err
	}
	return true, nil
}

type BuildImageOpts struct {
	Arch                   Arch
	SourceImageProject     string
	SourceImage            string
	ImageName              string
	CreateAttachedDiskOpts CreateDiskOpts
	SSHOpts                SSHOpts
	ModifyFunc             func(project, zone, insName string, sshOpts SSHOpts) error
}

const BuildImageMountPoint = "/mnt/image"

func (h *GceHelper) BuildImage(project, zone string, opts BuildImageOpts) error {
	if _, err := opts.SSHOpts.gcloudArgs(); err != nil {
		return err
	}
	insName := opts.ImageName
	attachedDiskName := fmt.Sprintf("%s-attached-disk", insName)
	if diskExists, err := h.DiskExists(project, zone, attachedDiskName); err != nil || diskExists {
		if err != nil {
			return fmt.Errorf("failed to check if disk %q exists: %w", attachedDiskName, err)
		}
		return fmt.Errorf("disk %q already exists in project %q zone %q", attachedDiskName, project, zone)
	}

	log.Println("creating instance...")
	inst, err := h.CreateInstance(insName, opts.Arch)
	if err != nil {
		return fmt.Errorf("failed to create instance: %w", err)
	}
	defer h.cleanupDeleteInstance(insName)
	log.Printf("instance created: %q", insName)

	if opts.Arch == ArchArm {
		machineType := path.Base(inst.MachineType)
		var diskType string
		switch machineType {
		case "t2a-standard-16":
			diskType = "pd-balanced"
		default:
			diskType = "hyperdisk-balanced"
		}
		opts.CreateAttachedDiskOpts.Type = fmt.Sprintf("zones/%s/diskTypes/%s", zone, diskType)
	}

	log.Println("creating disk...")
	if _, err := h.CreateDisk(opts.SourceImageProject, opts.SourceImage, attachedDiskName, opts.CreateAttachedDiskOpts); err != nil {
		return fmt.Errorf("failed to create disk: %w", err)
	}
	defer h.cleanupDeleteDisk(attachedDiskName)
	log.Printf("disk created: %q", attachedDiskName)

	log.Println("attaching disk...")
	if err := h.AttachDisk(insName, attachedDiskName); err != nil {
		return fmt.Errorf("failed to attach disk %q to instance %q: %v", attachedDiskName, insName, err)
	}
	defer h.cleanupDetachDisk(insName, attachedDiskName)
	log.Println("disk attached")

	log.Println("waiting for instance to become responsive over SSH...")
	if err := WaitForInstance(project, zone, insName, opts.SSHOpts); err != nil {
		return fmt.Errorf("instance failed to become responsive over SSH: %w", err)
	}
	log.Println("instance is responsive over SSH")

	if err := UploadBashScript(project, zone, insName, "fill_available_disk_space.sh", scripts.FillAvailableDiskSpace, opts.SSHOpts); err != nil {
		return fmt.Errorf("error uploading script: %v", err)
	}
	if err := RunCmd(project, zone, insName, "./fill_available_disk_space.sh", opts.SSHOpts); err != nil {
		return fmt.Errorf("fill_available_disk_space.sh failed: %v", err)
	}

	if err := UploadBashScript(project, zone, insName, "mount_attached_disk.sh", scripts.MountAttachedDisk, opts.SSHOpts); err != nil {
		return fmt.Errorf("error uploading script: %v", err)
	}
	if err := RunCmd(project, zone, insName, "./mount_attached_disk.sh "+BuildImageMountPoint, opts.SSHOpts); err != nil {
		return fmt.Errorf("mounting attached disk error: %v", err)
	}

	if err := opts.ModifyFunc(project, zone, insName, opts.SSHOpts); err != nil {
		return fmt.Errorf("modify func failed: %v", err)
	}

	if err := RunCmd(project, zone, insName, "sudo shutdown -h now", opts.SSHOpts); err != nil {
		return err
	}

	log.Printf("deleting instance %q...", insName)
	if err := h.StopInstance(insName); err != nil {
		return fmt.Errorf("error deleting instance: %v", err)
	}
	log.Println("instance deleted")

	log.Printf("creating image %q...", opts.ImageName)
	if err := h.CreateImage(insName, attachedDiskName, opts.ImageName); err != nil {
		return fmt.Errorf("failed to create image: %w", err)
	}
	log.Println("image created")
	return nil
}

func (h *GceHelper) waitForOperation(op *compute.Operation) error {
	for attempt := 0; attempt < 3 && op.Status != "DONE"; attempt++ {
		var err error
		op, err = h.Service.ZoneOperations.Wait(h.Project, h.Zone, op.Name).Do()
		if err != nil {
			return err
		}
		time.Sleep(30 * time.Second)
	}
	if op.Status != "DONE" {
		return fmt.Errorf("wait for operation %q: timed out", op.Name)
	}
	if op.Error != nil && len(op.Error.Errors) > 0 {
		var errMsgs []string
		for _, e := range op.Error.Errors {
			errMsgs = append(errMsgs, e.Message)
		}
		return fmt.Errorf("operation %q failed: %s", op.Name, strings.Join(errMsgs, "; "))
	}
	return nil
}

func (h *GceHelper) waitForGlobalOperation(op *compute.Operation) error {
	for attempt := 0; attempt < 3 && op.Status != "DONE"; attempt++ {
		var err error
		op, err = h.Service.GlobalOperations.Wait(h.Project, op.Name).Do()
		if err != nil {
			return err
		}
		time.Sleep(30 * time.Second)
	}
	if op.Status != "DONE" {
		return fmt.Errorf("wait for operation %q: timed out", op.Name)
	}
	if op.Error != nil && len(op.Error.Errors) > 0 {
		var errMsgs []string
		for _, e := range op.Error.Errors {
			errMsgs = append(errMsgs, e.Message)
		}
		return fmt.Errorf("operation %q failed: %s", op.Name, strings.Join(errMsgs, "; "))
	}
	return nil
}

func (h *GceHelper) cleanupDeleteDisk(disk string) {
	log.Printf("cleanup: deleting disk %q...", disk)
	if err := h.DeleteDisk(disk); err != nil {
		log.Printf("cleanup: error deleting disk: %v", err)
	} else {
		log.Println("cleanup: disk deleted")
	}
}

func (h *GceHelper) cleanupDeleteInstance(ins string) {
	log.Printf("cleanup: deleting instance %q...", ins)
	if err := h.DeleteInstance(ins); err != nil {
		log.Printf("cleanup: error deleting instance: %v", err)
	} else {
		log.Println("cleanup: instance deleted")
	}
}

func (h *GceHelper) cleanupDetachDisk(ins, disk string) {
	log.Printf("cleanup: detaching disk %q from instance %q...", disk, ins)
	if err := h.DetachDisk(ins, disk); err != nil {
		log.Printf("cleanup: error detaching disk: %v", err)
	} else {
		log.Println("cleanup: disk detached")
	}
}

type SSHVia string

const (
	// SSHViaExternalIP connects through the instance's external IP address.
	SSHViaExternalIP SSHVia = "external_ip"
	// SSHViaInternalIP connects through the instance's internal IP address
	// (`gcloud compute ssh --internal-ip`). Requires network access to the instance's VPC.
	SSHViaInternalIP SSHVia = "internal_ip"
)

type SSHOpts struct {
	Via SSHVia
}

func (o SSHOpts) gcloudArgs() ([]string, error) {
	switch o.Via {
	case "", SSHViaExternalIP:
		return []string{}, nil
	case SSHViaInternalIP:
		return []string{"--internal-ip"}, nil
	default:
		return nil, fmt.Errorf("invalid ssh via value: %q", o.Via)
	}
}

func WaitForInstance(project, zone, ins string, sshOpts SSHOpts) error {
	if _, err := sshOpts.gcloudArgs(); err != nil {
		return err
	}
	for attempt := 0; attempt < 10; attempt++ {
		time.Sleep(30 * time.Second)
		if err := RunCmdWithOpts(project, zone, ins, "uptime", RunCmdOpts{PrintOutput: false, SSHOpts: sshOpts}); err == nil {
			return nil
		}
	}
	return errors.New("waiting for instance timed out")
}

func UploadBashScript(project, zone, ins, scriptName, scriptContent string, sshOpts SSHOpts) error {
	r := strings.NewReplacer("\"", "\\\"", "$", "\\$")
	escapedContent := r.Replace(scriptContent)

	commands := []string{
		fmt.Sprintf("/usr/bin/echo \"%s\" > %s", escapedContent, scriptName),
		fmt.Sprintf("/usr/bin/cat %s", scriptName),
		fmt.Sprintf("/usr/bin/chmod +x %s", scriptName),
	}
	for _, c := range commands {
		if err := RunCmd(project, zone, ins, c, sshOpts); err != nil {
			return err
		}
	}
	return nil
}

func UploadFile(project, zone, ins, src string, dst string, sshOpts SSHOpts) error {
	sshArgs, err := sshOpts.gcloudArgs()
	if err != nil {
		return err
	}
	args := append([]string{"compute", "scp"}, sshArgs...)
	args = append(args, "--project", project, "--zone", zone, src, ins+":"+dst)
	return runCmd(RunCmdOpts{PrintOutput: true}, "gcloud", args...)
}

func RunCmd(project, zone, ins, cmd string, sshOpts SSHOpts) error {
	return RunCmdWithOpts(project, zone, ins, cmd, RunCmdOpts{PrintOutput: true, SSHOpts: sshOpts})
}

type RunCmdOpts struct {
	PrintOutput bool
	SSHOpts     SSHOpts
}

func RunCmdWithOpts(project, zone, ins, cmd string, opts RunCmdOpts) error {
	sshArgs, err := opts.SSHOpts.gcloudArgs()
	if err != nil {
		return err
	}
	args := append([]string{"compute", "ssh"}, sshArgs...)
	args = append(args, "--project", project, "--zone", zone, ins, "--command", cmd)
	return runCmd(opts, "gcloud", args...)
}

func runCmd(opts RunCmdOpts, name string, args ...string) error {
	cmd := exec.CommandContext(context.TODO(), name, args...)
	if opts.PrintOutput {
		cmd.Stdout = log.Writer()
		cmd.Stderr = log.Writer()
	}
	log.Printf("Executing command: `%s`\n", cmd.String())
	return cmd.Run()
}

func isStockoutError(err error) bool {
	if err == nil {
		return false
	}
	return strings.Contains(err.Error(), "STOCKOUT")
}
