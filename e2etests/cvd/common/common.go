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

// Package provides common functionality for launching and interacting
// with Cuttlefish instances for tests.
package e2etests

import (
	"bytes"
	"context"
	"encoding/json"
	"encoding/xml"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"log"
	"os"
	"os/exec"
	"os/signal"
	"path"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/bazelbuild/rules_go/go/runfiles"
)

// Checks if a file exists.
func FileExists(f string) bool {
	info, err := os.Stat(f)
	if errors.Is(err, fs.ErrNotExist) {
		return false
	}
	if info.IsDir() {
		return false
	}
	return true
}

// Checks if a directory exists.
func DirectoryExists(d string) bool {
	info, err := os.Stat(d)
	if errors.Is(err, fs.ErrNotExist) {
		return false
	}
	if !info.IsDir() {
		return false
	}
	return true
}

// Common state while running an e2etest.
type TestContext struct {
	t       *testing.T
	tempdir string

	// This is used instead of `T.Cleanup()` to support running commands during
	// cleanup. The context from `T.Context()` is cancelled before `T.Cleanup()`
	// registered cleanup functions are invoked.
	cleanups       []func()
	teardownCalled bool

	context   context.Context
	cancelled bool

	usePodcvd bool
}

// Output of running a command.
type CommandOutput struct {
	Stdout string
	Stderr string
}

func runCmdWithContextEnv(ctx context.Context, command []string, envvars map[string]string) (CommandOutput, error) {
	cmd := exec.CommandContext(ctx, command[0], command[1:]...)

	stdOutBuf := bytes.Buffer{}
	stdErrBuf := bytes.Buffer{}
	stdOutWriter := io.MultiWriter(&stdOutBuf, log.Writer())
	stdErrWriter := io.MultiWriter(&stdErrBuf, log.Writer())
	cmd.Stdout = stdOutWriter
	cmd.Stderr = stdErrWriter

	envvarPairs := []string{}
	for k, v := range envvars {
		envvarPairs = append(envvarPairs, fmt.Sprintf("%s=%s", k, v))
	}
	cmd.Env = os.Environ()
	cmd.Env = append(cmd.Env, envvarPairs...)

	log.Printf("Running `%s %s`\n", strings.Join(envvarPairs, " "), strings.Join(command, " "))
	err := cmd.Run()
	if err != nil {
		return CommandOutput{}, fmt.Errorf("`%s` failed: %w", strings.Join(command, " "), err)
	}

	return CommandOutput{Stdout: stdOutBuf.String(), Stderr: stdErrBuf.String()}, nil
}

// Runs the given command with the given set of envvars overrided.
func (tc *TestContext) RunCmdWithEnv(command []string, envvars map[string]string) (CommandOutput, error) {
	return runCmdWithContextEnv(tc.context, command, envvars)
}

// Waits for a device to be available via adb.
func (tc *TestContext) RunAdbWaitForDevice() error {
	ctx, cancel := context.WithTimeout(tc.context, 30*time.Second)
	defer cancel()
	if _, err := runCmdWithContextEnv(ctx, []string{"adb", "wait-for-device"}, map[string]string{}); err != nil {
		return fmt.Errorf("timed out waiting for Cuttlefish device to connect to adb: %w", err)
	}
	return nil
}

// Waits for a specific device serial to be available via adb.
func (tc *TestContext) RunAdbWaitForDeviceSerial(serial string) error {
	ctx, cancel := context.WithTimeout(tc.context, 30*time.Second)
	defer cancel()
	if _, err := runCmdWithContextEnv(ctx, []string{"adb", "-s", serial, "wait-for-device"}, map[string]string{}); err != nil {
		return fmt.Errorf("timed out waiting for device %s to connect to adb: %w", serial, err)
	}
	return nil
}

// Checks if adb shell is reachable for a given device serial.
func (tc *TestContext) IsAdbShellReachable(serial string) bool {
	ctx, cancel := context.WithTimeout(tc.context, 5*time.Second)
	defer cancel()
	res, err := runCmdWithContextEnv(ctx, []string{"adb", "-s", serial, "shell", "echo", "ping"}, map[string]string{})
	return err == nil && strings.Contains(res.Stdout, "ping")
}

// Waits for a device serial to disconnect from adb within the given timeout.
func (tc *TestContext) WaitForDeviceOffline(serial string, timeoutSeconds int) error {
	ctx, cancel := context.WithTimeout(tc.context, time.Duration(timeoutSeconds)*time.Second)
	defer cancel()
	if _, err := runCmdWithContextEnv(ctx, []string{"adb", "-s", serial, "wait-for-disconnect"}, map[string]string{}); err != nil {
		return fmt.Errorf("device %s did not disconnect within %d seconds: %w", serial, timeoutSeconds, err)
	}
	return nil
}

// Runs the given command with the existing envvars.
func (tc *TestContext) RunCmd(args ...string) (CommandOutput, error) {
	command := []string{}
	command = append(command, args...)
	return tc.RunCmdWithEnv(command, map[string]string{})
}

// Returns the binary name to test.
func (tc *TestContext) TargetBin() string {
	if tc.usePodcvd {
		return "podcvd"
	}
	return "cvd"
}

// Returns the test's temporary directory.
func (tc *TestContext) TempDir() string {
	return tc.tempdir
}

// Common parameters passed to `cvd fetch`.
type FetchArgs struct {
	AndroidEfiLoaderBuildBranch   string
	AndroidEfiLoaderBuildTarget   string
	AndroidEfiLoaderBuildArtifact string
	BootloaderBuildBranch         string
	BootloaderBuildTarget         string
	DefaultBuildBranch            string
	DefaultBuildTarget            string
	KernelBuildBranch             string
	KernelBuildTarget             string
	SubstituteOnly                bool
	TestSuiteBuildBranch          string
	TestSuiteBuildTarget          string
}

// Common parameters passed to `cvd create`.
type CreateArgs struct {
	Args []string
}

// Common parameters to fetch and create a Cuttlefish device.
type FetchAndCreateArgs struct {
	Fetch  FetchArgs
	Create CreateArgs
}

func buildFetchCmd(bin, targetDir, credentialSource string, args FetchArgs) []string {
	fetchCmd := []string{
		bin,
		"fetch",
		fmt.Sprintf("--default_build=%s/%s", args.DefaultBuildBranch, args.DefaultBuildTarget),
		fmt.Sprintf("--target_directory=%s", targetDir),
	}
	if args.AndroidEfiLoaderBuildBranch != "" && args.AndroidEfiLoaderBuildTarget != "" {
		efiBuild := fmt.Sprintf("%s/%s", args.AndroidEfiLoaderBuildBranch, args.AndroidEfiLoaderBuildTarget)
		if args.AndroidEfiLoaderBuildArtifact != "" {
			efiBuild = fmt.Sprintf("%s{%s}", efiBuild, args.AndroidEfiLoaderBuildArtifact)
		}
		fetchCmd = append(fetchCmd, fmt.Sprintf("--android_efi_loader_build=%s", efiBuild))
	}
	if args.BootloaderBuildBranch != "" && args.BootloaderBuildTarget != "" {
		fetchCmd = append(fetchCmd, fmt.Sprintf("--bootloader_build=%s/%s", args.BootloaderBuildBranch, args.BootloaderBuildTarget))
	}
	if args.KernelBuildBranch != "" && args.KernelBuildTarget != "" {
		fetchCmd = append(fetchCmd, fmt.Sprintf("--kernel_build=%s/%s", args.KernelBuildBranch, args.KernelBuildTarget))
	}
	if args.TestSuiteBuildBranch != "" && args.TestSuiteBuildTarget != "" {
		fetchCmd = append(fetchCmd, fmt.Sprintf("--test_suites_build=%s/%s", args.TestSuiteBuildBranch, args.TestSuiteBuildTarget))
	}
	if args.SubstituteOnly {
		fetchCmd = append(fetchCmd, "--host_substitutions=only")
	}
	if credentialSource != "" {
		fetchCmd = append(fetchCmd, fmt.Sprintf("--credential_source=%s", credentialSource))
	}
	return fetchCmd
}

// ParseFetcherConfigBuildID returns the build_id recorded in a fetcher_config.json
// payload for any entry matching the given source name (case-insensitive).
func ParseFetcherConfigBuildID(data []byte, source string) (string, error) {
	var cfg struct {
		CvdFiles map[string]struct {
			Source  string `json:"source"`
			BuildID string `json:"build_id"`
		} `json:"cvd_files"`
	}
	if err := json.Unmarshal(data, &cfg); err != nil {
		return "", fmt.Errorf("failed to parse fetcher_config.json: %w", err)
	}
	for _, entry := range cfg.CvdFiles {
		if strings.EqualFold(entry.Source, source) && entry.BuildID != "" {
			return entry.BuildID, nil
		}
	}
	return "", fmt.Errorf("no build_id found in fetcher_config.json for source %q", source)
}

// FetcherConfigBuildID returns the build_id recorded in <tempdir>/fetcher_config.json
// for the given fetch source (e.g. "bootloader_build", "kernel_build").
func (tc *TestContext) FetcherConfigBuildID(source string) (string, error) {
	data, err := os.ReadFile(filepath.Join(tc.tempdir, "fetcher_config.json"))
	if err != nil {
		return "", fmt.Errorf("failed to read fetcher_config.json: %w", err)
	}
	return ParseFetcherConfigBuildID(data, source)
}

// ReadLog returns the contents of a Cuttlefish log file via `cvd logs --print`.
func (tc *TestContext) ReadLog(logName string) (string, error) {
	res, err := tc.RunCmd(tc.TargetBin(), "logs", "--print", logName)
	if err != nil {
		return "", fmt.Errorf("failed to read log %q: %w", logName, err)
	}
	return res.Stdout, nil
}

// Performs `cvd fetch <args>`.
func (tc *TestContext) CVDFetch(args FetchArgs) (CommandOutput, error) {
	log.Printf("Fetching...")
	fetchCmd := buildFetchCmd(tc.TargetBin(), tc.tempdir, os.Getenv("CREDENTIAL_SOURCE"), args)
	res, err := tc.RunCmd(fetchCmd...)
	if err != nil {
		log.Printf("Failed to fetch: %w", err)
		return res, err
	}

	// Android CTS includes some files with a `kernel` suffix which confuses the
	// Cuttlefish launcher prior to
	// https://github.com/google/android-cuttlefish/commit/881728ed85329afaeb16e3b849d60c7a32fedcb7.
	log.Printf("Adjusting fetcher_config.json to work around old launcher limitation...")
	tc.RunCmd("sed", "-i", `s|_kernel\"|_kernel_zzz\"|g`, path.Join(tc.tempdir, "/fetcher_config.json"))

	log.Printf("Fetch completed!")

	return res, nil
}

// Performs `cvd create <args>`.
func (tc *TestContext) CVDCreate(args CreateArgs) (CommandOutput, error) {
	tempdirEnv := map[string]string{
		"HOME": tc.tempdir,
	}

	createCmd := []string{tc.TargetBin(), "--verbosity=DEBUG", "create"}
	createCmd = append(createCmd, "--report_anonymous_usage_stats=y")
	createCmd = append(createCmd, "--undefok=report_anonymous_usage_stats")
	if os.Getenv("DISABLE_CROSVM_SANDBOX") == "true" {
		createCmd = append(createCmd, "--enable_sandbox=false")
	}
	if len(args.Args) > 0 {
		createCmd = append(createCmd, args.Args...)
	}
	res, err := tc.RunCmdWithEnv(createCmd, tempdirEnv)
	if err != nil {
		log.Printf("Failed to create instance(s): %w", err)
		return res, err
	}

	tc.Cleanup(func() { tc.CVDStop() })
	return res, nil
}

// Runs a cvd command with the test environment (HOME=tempdir).
func (tc *TestContext) RunCVD(args ...string) (CommandOutput, error) {
	tempdirEnv := map[string]string{
		"HOME": tc.tempdir,
	}
	cvdCmd := append([]string{tc.TargetBin()}, args...)
	return tc.RunCmdWithEnv(cvdCmd, tempdirEnv)
}

// Performs `HOME=<testdir> bin/launch_cvd <args>`.
func (tc *TestContext) LaunchCVD(args CreateArgs) error {
	tempdirEnv := map[string]string{
		"HOME": tc.tempdir,
	}

	createCmd := []string{"bin/launch_cvd", "--daemon"}
	createCmd = append(createCmd, "--report_anonymous_usage_stats=y")
	createCmd = append(createCmd, "--undefok=report_anonymous_usage_stats")
	if len(args.Args) > 0 {
		createCmd = append(createCmd, args.Args...)
	}
	if _, err := tc.RunCmdWithEnv(createCmd, tempdirEnv); err != nil {
		log.Printf("Failed to create instance(s): %w", err)
		return err
	}

	tc.Cleanup(func() { tc.StopCVD() })
	return nil
}

// Performs `HOME=<testdir> bin/stop_cvd`.
func (tc *TestContext) StopCVD() error {
	tempdirEnv := map[string]string{
		"HOME": tc.tempdir,
	}

	stopCmd := []string{"bin/stop_cvd"}
	if _, err := tc.RunCmdWithEnv(stopCmd, tempdirEnv); err != nil {
		log.Printf("Failed to stop instance(s): %w", err)
		return err
	}

	return nil
}

// Performs `cvd powerwash`.
func (tc *TestContext) CVDPowerwash() error {
	tempdirEnv := map[string]string{
		"HOME": tc.tempdir,
	}

	createCmd := []string{tc.TargetBin(), "powerwash"}
	if _, err := tc.RunCmdWithEnv(createCmd, tempdirEnv); err != nil {
		log.Printf("Failed to powerwash instance(s): %w", err)
		return err
	}

	return nil
}

// Environment variables set when running `cvd create --config_file`.
type LoadEnvVariables struct {
	// Sets the CURL_CA_BUNDLE environment variable.
	CurlCABundle string
}

// Common parameters for `cvd create --config_file`.
type LoadArgs struct {
	ConfigFile   string
	EnvVariables LoadEnvVariables
}

func CreateLoadConfigFile(t *testing.T, contents string) string {
	t.Helper()
	configpath := path.Join(t.TempDir(), "cvd_load_config.json")
	if err := os.WriteFile(configpath, []byte(contents), 0644); err != nil {
		t.Fatalf("failed to write load config to %s: %v", configpath, err)
	}
	return configpath
}

// Performs `cvd create --config_file`.
func (tc *TestContext) CVDCreateWithConfigFile(args LoadArgs) error {
	log.Printf("Creating instance(s) via `cvd create --config_file`...")
	loadCmd := []string{
		tc.TargetBin(),
		"create",
		"--config_file=" + args.ConfigFile,
		"--base_directory=" + tc.tempdir,
	}
	credentialArg := os.Getenv("CREDENTIAL_SOURCE")
	if credentialArg != "" {
		loadCmd = append(loadCmd, fmt.Sprintf("--credential_source=%s", credentialArg))
	}
	env := map[string]string{"HOME": tc.t.TempDir()}
	if args.EnvVariables.CurlCABundle != "" {
		env["CURL_CA_BUNDLE"] = args.EnvVariables.CurlCABundle
	}
	if _, err := tc.RunCmdWithEnv(loadCmd, env); err != nil {
		log.Printf("Failed to perform `cvd create --config_file`: %v", err)
		return err
	}
	log.Printf("Created instance(s) via `cvd create --config_file`!")

	tc.Cleanup(func() { tc.CVDStop() })
	return nil
}

func (tc *TestContext) GetMetricsDir() (string, error) {
	res, err := tc.RunCmd(tc.TargetBin(), "fleet")
	if err != nil {
		return "", fmt.Errorf("failed to run `cvd fleet`")
	}

	re := regexp.MustCompile(`"metrics_dir" : "(.*)",`)
	matches := re.FindStringSubmatch(res.Stdout)
	if len(matches) != 2 {
		return "", fmt.Errorf("failed to find metrics directory")
	}

	metricsdir := matches[1]
	if !DirectoryExists(metricsdir) {
		return "", fmt.Errorf("failed to find directory %s", metricsdir)
	}
	return metricsdir, nil
}

func (tc *TestContext) GetSyspropString(key string) (string, error) {
	res, err := tc.RunCmd("adb", "shell", "getprop", key)
	if err != nil {
		return "", fmt.Errorf("failed to get sysprop %s: %w", key, err)
	}
	return strings.TrimSpace(res.Stdout), nil
}

func (tc *TestContext) GetSyspropStringForDevice(serial, key string) (string, error) {
	res, err := tc.RunCmd("adb", "-s", serial, "shell", "getprop", key)
	if err != nil {
		return "", fmt.Errorf("failed to get sysprop %s on device %s: %w", key, serial, err)
	}
	return strings.TrimSpace(res.Stdout), nil
}

// Creates a standard environment for an e2etests.
func (tc *TestContext) SetUp(t *testing.T) {
	tc.t = t
	tc.teardownCalled = false
	cancellableContext, cancel := context.WithCancel(t.Context())
	tc.context = cancellableContext
	tc.usePodcvd = os.Getenv("USE_PODCVD") == "true"

	log.Printf("Initializing %s test...", tc.t.Name())

	log.Printf("Cleaning up any pre-existing instances...")
	if _, err := tc.RunCmd(tc.TargetBin(), "reset", "-y"); err != nil {
		log.Printf("Failed to cleanup any pre-existing instances: %w", err)
	}
	log.Printf("Finished cleaning up any pre-existing instances!")

	log.Printf("Starting adb server...")
	if _, err := tc.RunCmd("adb", "start-server"); err != nil {
		log.Printf("Failed to start adb server: %v", err)
	}

	tc.tempdir = tc.t.TempDir()

	log.Printf("Chdir to %s", tc.tempdir)
	tc.t.Chdir(tc.tempdir)

	marker := os.Getenv("LOCAL_DEBIAN_SUBSTITUTION_MARKER_FILE")
	if marker != "" {
		marker, err := runfiles.Rlocation(marker)
		if err != nil {
			tc.t.Fatalf("failed to find substituion runfile from %s: %w", marker, err)
		}

		full, err := filepath.EvalSymlinks(marker)
		if err != nil {
			tc.t.Fatalf("failed to read substituion marker full path from %s: %w", marker, err)
		}

		tc.t.Setenv("LOCAL_DEBIAN_SUBSTITUTION_MARKER_FILE", full)
	}

	log.Printf("Initialized %s test!", tc.t.Name())

	sigChan := make(chan os.Signal, 10)
	signal.Notify(sigChan, os.Interrupt, syscall.SIGTERM)

	go func() {
		for sig := range sigChan {
			t.Errorf("Received signal '%s'", sig.String())
			tc.cancelled = true
			cancel()
		}
	}()

	if tc.cancelled {
		t.Fatalf("Previous test was cancelled")
	}

	tc.t.Cleanup(func() {
		if !tc.teardownCalled {
			tc.t.Fatalf("Test %s forgot to call TearDown().", tc.t.Name())
		}
	})
}

// Registers a callback to run during test teardown.
func (tc *TestContext) Cleanup(f func()) {
	tc.cleanups = append(tc.cleanups, f)
}

// Destroys a standard environment for an e2etests.
func (tc *TestContext) TearDown() {
	log.Printf("Cleaning up after test...")
	tc.teardownCalled = true

	log.Printf("Running registered cleanup callbacks...")
	for i := len(tc.cleanups) - 1; i >= 0; i-- {
		tc.cleanups[i]()
	}
	log.Printf("Finished running registered cleanup callbacks!")

	outdir := os.Getenv("TEST_UNDECLARED_OUTPUTS_DIR")
	if outdir != "" {
		testoutdir := path.Join(outdir, tc.t.Name())

		err := os.MkdirAll(testoutdir, os.ModePerm)
		if err == nil {
			log.Printf("Copying logs to test output directory...")

			patterns := [...]string{
				"cuttlefish_runtime/cuttlefish_config.json",
				"cuttlefish_runtime/logcat",
				"cuttlefish_runtime/*.log",
				"fetch.log",
				// `cvd create --config_file=` cases have an extra directory layer
				"home/cuttlefish_runtime/cuttlefish_config.json",
				"home/cuttlefish_runtime/logcat",
				"home/cuttlefish_runtime/*.log",
				"artifacts/fetch.log",
			}
			for _, pattern := range patterns {
				matches, err := filepath.Glob(path.Join(tc.tempdir, pattern))
				if err == nil {
					for _, file := range matches {
						_, err := tc.RunCmd("cp", "--dereference", file, testoutdir)
						if err != nil {
							log.Printf("failed to copy %s to %s: %w", file, testoutdir, err)
						}
					}
				} else {
					log.Printf("failed to glob files matching %s: %w", pattern, err)
				}
			}

			instancePatterns := [...]string{
				"cuttlefish/instances/*",
				"home/cuttlefish/instances/*",
			}
			for _, pattern := range instancePatterns {
				matches, err := filepath.Glob(path.Join(tc.tempdir, pattern))
				if err == nil {
					for _, instancedir := range matches {
						instance := filepath.Base(instancedir)

						outinstancedir := path.Join(testoutdir, fmt.Sprintf("instance_%s", instance))
						err := os.MkdirAll(outinstancedir, os.ModePerm)
						if err == nil {
							logdir := path.Join(instancedir, "logs")
							_, err := runCmdWithContextEnv(context.TODO(), []string{"cp", "-r", "--dereference", logdir, outinstancedir}, map[string]string{})
							if err != nil {
								log.Printf("failed to copy %s to %s: %w", logdir, outinstancedir, err)
							}
						}
					}
				}
			}

			// gather cvd V2 metrics files, if they exist
			metricsdir, err := tc.GetMetricsDir()
			if err != nil {
				log.Printf("Failed to find v2 metrics directory: %w", err)
				log.Printf("falling back to `temp_dir/metrics`")
				metricsdir = path.Join(tc.tempdir, "metrics")
			}
			outmetricsdir := path.Join(testoutdir, "metrics_files")
			err = os.MkdirAll(outmetricsdir, os.ModePerm)
			if err == nil {
				_, err := runCmdWithContextEnv(context.TODO(), []string{"cp", "-r", "--dereference", metricsdir, outmetricsdir}, map[string]string{})
				if err != nil {
					log.Printf("failed to copy %s to %s: %w", metricsdir, outmetricsdir, err)
				}
			}

			log.Printf("Finished copying logs to test output directory!")
		} else {
			log.Printf("failed to mkdir output directory %s: %w", outdir, err)
		}
	}

	runCmdWithContextEnv(context.TODO(), []string{tc.TargetBin(), "reset", "-y"}, map[string]string{})

	log.Printf("Finished cleaning up after test!")
}

func xtsTradefedPath(args XtsArgs) string {
	return fmt.Sprintf("android-%s/tools/%s-tradefed", args.XtsType, args.XtsType)
}

func findLocalXTS(cuttlefishArgs FetchAndCreateArgs, xtsArgs XtsArgs) string {
	// TODO: explore adding a non-user-specific cache option to cvd.

	homedir, err := os.UserHomeDir()
	if err != nil {
		user := os.Getenv("USER")
		if user == "" {
			return ""
		}
		homedir = path.Join("/home", user)
	}

	possibleDir := path.Join(homedir, cuttlefishArgs.Fetch.TestSuiteBuildBranch, cuttlefishArgs.Fetch.TestSuiteBuildTarget)
	log.Printf("Checking %s", possibleDir)
	if !DirectoryExists(possibleDir) {
		return ""
	}

	possibleTradefed := path.Join(possibleDir, xtsTradefedPath(xtsArgs))
	if !FileExists(possibleTradefed) {
		return ""
	}

	return possibleDir
}

type xtsTest struct {
	Name   string `xml:"name,attr"`
	Result string `xml:"result,attr"`
}

type xtsTestCase struct {
	Name  string    `xml:"name,attr"`
	Tests []xtsTest `xml:"Test"`
}

type xtsModule struct {
	Name      string        `xml:"name,attr"`
	TestCases []xtsTestCase `xml:"TestCase"`
}

type xtsSummary struct {
	Pass         int `xml:"pass,attr"`
	Failed       int `xml:"failed,attr"`
	ModulesDone  int `xml:"modules_done,attr"`
	ModulesTotal int `xml:"modules_total,attr"`
}

type xtsResult struct {
	Summary xtsSummary  `xml:"Summary"`
	Modules []xtsModule `xml:"Module"`
}

// Common parameters for running CTS/VTS/etc.
type XtsArgs struct {
	XtsArgs []string
	XtsType string
}

// Fetches a given Cuttlefish build, creates a Cufflefish instance, and runs CTS/VTS/etc against the device.
func RunXts(t *testing.T, cuttlefishArgs FetchAndCreateArgs, xtsArgs XtsArgs) {
	tc := TestContext{}
	tc.SetUp(t)
	defer tc.TearDown()

	localXtsDir := findLocalXTS(cuttlefishArgs, xtsArgs)
	if localXtsDir != "" {
		log.Printf("Re-using existing XTS at %s", localXtsDir)
		cuttlefishArgs.Fetch.TestSuiteBuildBranch = ""
		cuttlefishArgs.Fetch.TestSuiteBuildTarget = ""
	} else {
		log.Printf("Failed to find existing XTS, will fetch.")
	}

	if _, err := tc.CVDFetch(cuttlefishArgs.Fetch); err != nil {
		t.Fatal(err)
	}

	if _, err := tc.CVDCreate(cuttlefishArgs.Create); err != nil {
		t.Fatal(err)
	}

	if err := tc.RunAdbWaitForDevice(); err != nil {
		t.Fatalf("failed to wait for Cuttlefish device to connect to adb: %w", err)
	}

	xtsDir := "test_suites"
	if localXtsDir != "" {
		xtsDir = localXtsDir
	}

	log.Printf("Chdir to %s", xtsDir)
	tc.t.Chdir(xtsDir)

	log.Printf("Running XTS...")
	xtsCommand := []string{
		xtsTradefedPath(xtsArgs),
		"run",
		"commandAndExit",
		xtsArgs.XtsType,
		"--log-level-display=INFO",
	}
	xtsCommand = append(xtsCommand, xtsArgs.XtsArgs...)
	if _, err := tc.RunCmd(xtsCommand...); err != nil {
		t.Fatalf("failed to fully run XTS: %w", err)
	}
	log.Printf("Finished running XTS!")

	log.Printf("Parsing XTS results...")
	xtsResultsPath := path.Join(fmt.Sprintf("android-%s", xtsArgs.XtsType), "results", "latest", "test_result.xml")
	xtsResultsBytes, err := os.ReadFile(xtsResultsPath)
	if err != nil {
		t.Fatalf("failed to read XTS XML results from %s: %w", xtsResultsPath, err)
	}

	var xtsResult xtsResult
	if err := xml.Unmarshal([]byte(xtsResultsBytes), &xtsResult); err != nil {
		t.Fatalf("failed to parse XTS XML results from %s: %w", xtsResultsPath, err)
	}

	for _, xtsModule := range xtsResult.Modules {
		for _, xtsTestCase := range xtsModule.TestCases {
			for _, xtsTest := range xtsTestCase.Tests {
				testname := fmt.Sprintf("%s#%s", xtsTestCase.Name, xtsTest.Name)
				t.Run(testname, func(t *testing.T) {
					log.Printf("%s result: %s", testname, xtsTest.Result)
					if strings.HasPrefix(xtsTest.Result, "fail") {
						t.Error("XTS test failed, see logs")
					}
				})
			}
		}
	}
	log.Printf("Finished parsing XTS results!", err)
}
