// Copyright 2021 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package orchestrator

import (
	"encoding/json"
	"fmt"
	"io"
	"log"
	"mime"
	"mime/multipart"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	apiv1 "github.com/google/android-cuttlefish/frontend/src/host_orchestrator/api/v1"
	"github.com/google/android-cuttlefish/frontend/src/host_orchestrator/orchestrator/cvd"
	"github.com/google/android-cuttlefish/frontend/src/host_orchestrator/orchestrator/debug"
	"github.com/google/android-cuttlefish/frontend/src/liboperator/operator"

	"github.com/google/uuid"
	"github.com/gorilla/mux"
)

const HeaderBuildAPICreds = "X-Cutf-Host-Orchestrator-BuildAPI-Creds"
const HeaderUserProject = "X-Cutf-Host-Orchestrator-BuildAPI-Creds-User-Project-ID"

const (
	URLQueryKeyIncludeAdbBugReport = "include_adb_bugreport"
)

type Config struct {
	Paths                  IMPaths
	AndroidBuildServiceURL string
	BuildAPICredentials    BuildAPICredentialsConfig
}

type BuildAPICredentialsConfig struct {
	UseGCEMetadata bool
}

type Controller struct {
	Config                  Config
	OperationManager        OperationManager
	WaitOperationDuration   time.Duration
	UserArtifactsManager    UserArtifactsManager
	ImageDirectoriesManager ImageDirectoriesManager
	DebugVariablesManager   *debug.VariablesManager
}

func (c *Controller) AddRoutes(router *mux.Router) {
	router.Handle("/cvds",
		httpHandler(newCreateCVDHandler(c.Config, c.OperationManager, c.UserArtifactsManager))).Methods("POST")
	router.Handle("/cvds", httpHandler(&listCVDsHandlerAll{Config: c.Config})).Methods("GET")
	router.Handle("/cvds/{group}", httpHandler(&listCVDsHandler{Config: c.Config})).Methods("GET")
	router.Handle("/cvds/{group}/{name}", httpHandler(&listCVDsHandler{Config: c.Config})).Methods("GET")
	router.PathPrefix("/cvds/{group}/{name}/logs").Handler(&getCVDLogsHandler{Config: c.Config}).Methods("GET")
	router.Handle("/cvds/{group}/:start",
		httpHandler(newExecCVDGroupCommandHandler(c.Config, c.OperationManager, &startCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/:stop",
		httpHandler(newExecCVDGroupCommandHandler(c.Config, c.OperationManager, &stopCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}",
		httpHandler(newExecCVDGroupCommandHandler(c.Config, c.OperationManager, &removeCvdCommand{}))).Methods("DELETE")
	// Append `include_adb_bugreport=true` query parameter to include a device `adb bugreport` in the cvd bugreport.
	router.Handle("/cvds/{group}/:bugreport",
		httpHandler(newCreateCVDBugReportHandler(c.Config, c.OperationManager))).Methods("POST")
	router.Handle("/cvds/{group}/{name}",
		httpHandler(newExecCVDGroupCommandHandler(c.Config, c.OperationManager, &removeCvdCommand{}))).Methods("DELETE")
	router.Handle("/cvds/{group}/{name}/:start",
		httpHandler(newStartCVDInstanceHandler(c.Config, c.OperationManager))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/:stop",
		httpHandler(newExecCVDInstanceCommandHandler(c.Config, c.OperationManager, &stopCvdInstanceCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/:powerwash",
		httpHandler(newExecCVDInstanceCommandHandler(c.Config, c.OperationManager, &powerwashCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/:powerbtn",
		httpHandler(newExecCVDInstanceCommandHandler(c.Config, c.OperationManager, &powerbtnCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/:restart",
		httpHandler(newExecCVDInstanceCommandHandler(c.Config, c.OperationManager, &restartCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/:start_screen_recording",
		httpHandler(newExecCVDInstanceCommandHandler(c.Config, c.OperationManager, &startScreenRecordingCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/:stop_screen_recording",
		httpHandler(newExecCVDInstanceCommandHandler(c.Config, c.OperationManager, &stopScreenRecordingCvdCommand{}))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/displays",
		httpHandler(newCreateDisplayAddHandler(c.Config, c.OperationManager))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/displays",
		httpHandler(newCreateDisplayListHandler(c.Config, c.OperationManager))).Methods("GET")
	router.Handle("/cvds/{group}/{name}/displays/{displayNumber}",
		httpHandler(newCreateDisplayRemoveHandler(c.Config, c.OperationManager))).Methods("DELETE")
	router.Handle("/cvds/{group}/{name}/displays/{displayNumber}/:screenshot",
		httpHandler(newCreateDisplayScreenshotHandler(c.Config, c.OperationManager))).Methods("GET")
	router.Handle("/cvds/{group}/{name}/screen_recordings/{recording_name}",
		&getScreenRecordingHandler{Config: c.Config}).Methods("GET")
	router.Handle("/cvds/{group}/{name}/screen_recordings",
		httpHandler(newListScreenRecordingsHandler(c.Config))).Methods("GET")
	router.Handle("/cvds/{group}/{name}/event_devices",
		httpHandler(newListEventDevicesHandler(c.Config))).Methods("GET")
	router.Handle("/cvds/{group}/{name}/event_devices/{device_name:[^/:]+}:inject",
		httpHandler(newInjectInputEventsHandler(c.Config, c.OperationManager))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/event_devices/{device_name}/:inject",
		httpHandler(newInjectInputEventsHandler(c.Config, c.OperationManager))).Methods("POST")
	router.Handle("/cvds/{group}/{name}/snapshots",
		httpHandler(newCreateSnapshotHandler(c.Config, c.OperationManager))).Methods("POST")
	router.Handle("/operations", httpHandler(&listOperationsHandler{om: c.OperationManager})).Methods("GET")
	router.Handle("/operations/{name}", httpHandler(&getOperationHandler{om: c.OperationManager})).Methods("GET")
	// The expected response of the operation in case of success.  If the original method returns no data on
	// success, such as `Delete`, response will be empty. If the original method is standard
	// `Get`/`Create`/`Update`, the response should be the relevant resource encoded in JSON format.
	router.Handle("/operations/{name}/result",
		httpHandler(&getOperationResultHandler{om: c.OperationManager})).Methods("GET")
	// Same as `/operations/{name}/result but waits for the specified operation to be DONE or for the request
	// to approach the specified deadline, `503 Service Unavailable` error will be returned if the deadline is
	// reached. Be prepared to retry if the deadline was reached.
	router.Handle("/operations/{name}/:wait",
		httpHandler(&waitOperationHandler{c.OperationManager, c.WaitOperationDuration})).Methods("POST")
	router.Handle("/cvdbugreports/{uuid}", &downloadCVDBugReportHandler{c.Config}).Methods("GET")
	router.Handle("/cvdbugreports/{uuid}", httpHandler(&deleteCVDBugReportHandler{c.Config})).Methods("DELETE")
	router.Handle("/snapshots/{id}", httpHandler(&deleteSnapshotHandler{c.Config, c.OperationManager})).Methods("DELETE")
	router.Handle("/v1/userartifacts/{checksum}",
		httpHandler(&uploadUserArtifactHandler{c.UserArtifactsManager})).Methods("PUT")
	router.Handle("/v1/userartifacts/{checksum}",
		httpHandler(&statUserArtifactHandler{c.UserArtifactsManager})).Methods("GET")
	router.Handle("/v1/userartifacts/{checksum}/:extract",
		httpHandler(&extractUserArtifactHandler{c.OperationManager, c.UserArtifactsManager})).Methods("POST")
	router.Handle("/cvd_imgs_dirs", httpHandler(&createImageDirectoryHandler{c.ImageDirectoriesManager, c.OperationManager})).Methods("POST")
	router.Handle("/cvd_imgs_dirs", httpHandler(&listImageDirectoriesHandler{c.ImageDirectoriesManager})).Methods("GET")
	router.Handle("/cvd_imgs_dirs/{id}", httpHandler(&updateImageDirectoryHandler{c.ImageDirectoriesManager, c.OperationManager, c.UserArtifactsManager})).Methods("PUT")
	router.Handle("/cvd_imgs_dirs/{id}", httpHandler(&deleteImageDirectoryHandler{c.ImageDirectoriesManager, c.OperationManager})).Methods("DELETE")
	router.Handle("/reset", httpHandler(&resetCVDHandler{c.OperationManager})).Methods("POST")
	// Debug endpoints.
	router.Handle("/_debug/varz", httpHandler(&getDebugVariablesHandler{c.DebugVariablesManager})).Methods("GET")
	router.Handle("/_debug/statusz", okHandler()).Methods("GET")
}

type handler interface {
	Handle(r *http.Request) (interface{}, error)
}

func httpHandler(h handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		log.Printf("handling request(%p) started %s %s", r, r.Method, r.URL.Path)
		defer log.Printf("handling request(%p) ended", r)

		res, err := h.Handle(r)
		if err != nil {
			log.Printf("request %q failed with error: %v", r.Method+" "+r.URL.Path, err)
			replyJSONErr(w, err)
			return
		}
		if res == nil {
			w.WriteHeader(http.StatusOK)
			return
		}
		replyJSONOK(w, res)
	})
}

func replyJSONOK(w http.ResponseWriter, obj interface{}) error {
	return replyJSON(w, obj, http.StatusOK)
}

func replyJSONErr(w http.ResponseWriter, err error) error {
	appErr, ok := err.(*operator.AppError)
	if !ok {
		appErr, _ = (operator.NewInternalError("Internal server error", err)).(*operator.AppError)
	}
	return replyJSON(w, appErr.JSONResponse(), appErr.StatusCode)
}

func replyJSON(w http.ResponseWriter, obj interface{}, statusCode int) error {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(statusCode)
	encoder := json.NewEncoder(w)
	return encoder.Encode(obj)
}

type createCVDHandler struct {
	Config        Config
	OM            OperationManager
	UADirResolver UserArtifactsDirResolver
}

func newCreateCVDHandler(c Config, om OperationManager, uadr UserArtifactsManager) *createCVDHandler {
	return &createCVDHandler{
		Config:        c,
		OM:            om,
		UADirResolver: uadr,
	}
}

// CreateCVD godoc
//
//	@Summary		Creates cuttlefish instances
//	@Description	Creates cuttlefish instances
//	@Accept			json
//	@Produce		json
//	@Param			CreateCVDRequest						body		apiv1.CreateCVDRequest	true	"CreateCVDRequest object instance"
//	@Param			X-Cutf-Host-Orchestrator-BuildAPI-Creds	header		string					false	"Use this header for forwarding EUC towards the Android Build API"
//	@Success		200										{object}	apiv1.CreateCVDResponse
//	@Router			/cvds [post]
func (h *createCVDHandler) Handle(r *http.Request) (interface{}, error) {
	req := &apiv1.CreateCVDRequest{}
	err := json.NewDecoder(r.Body).Decode(req)
	if err != nil {
		return nil, operator.NewBadRequestError("Malformed JSON in request", err)
	}
	creds := getFetchCredentials(h.Config.BuildAPICredentials, r)
	opts := CreateCVDActionOpts{
		Request:                  req,
		HostValidator:            &HostValidator{ExecContext: exec.CommandContext},
		Paths:                    h.Config.Paths,
		OperationManager:         h.OM,
		ExecContext:              exec.CommandContext,
		UserArtifactsDirResolver: h.UADirResolver,
		FetchCredentials:         creds,
		BuildAPIBaseURL:          h.Config.AndroidBuildServiceURL,
	}
	return NewCreateCVDAction(opts).Run()
}

type listCVDsHandlerAll struct {
	Config Config
}

// ListCVDs all godoc
//
//	@Summary		List all cuttlefish instances
//	@Description	List all cuttlefish instances
//	@Produce		json
//	@Success		200	{object}	apiv1.ListCVDsResponse
//	@Router			/cvds [get]
func (h *listCVDsHandlerAll) Handle(r *http.Request) (interface{}, error) {
	opts := ListCVDsActionOpts{
		Paths:       h.Config.Paths,
		ExecContext: exec.CommandContext,
	}
	return NewListCVDsAction(opts).Run()
}

type listCVDsHandler struct {
	Config Config
}

// ListCVDs by group godoc
//
//	@Summary		List cuttlefish instances in a group
//	@Description	List cuttlefish instances in a group
//	@Produce		json
//	@Param			group	path		string	true	"Group Name"
//	@Success		200		{object}	apiv1.ListCVDsResponse
//	@Router			/cvds/{group} [get]
func (h *listCVDsHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	opts := ListCVDsActionOpts{
		Group:       vars["group"],
		Name:        vars["name"],
		Paths:       h.Config.Paths,
		ExecContext: exec.CommandContext,
	}
	return NewListCVDsAction(opts).Run()
}

type execCVDGroupCommandHandler struct {
	Config  Config
	OM      OperationManager
	Command execCvdGroupCommand
}

func newExecCVDGroupCommandHandler(c Config, om OperationManager, command execCvdGroupCommand) *execCVDGroupCommandHandler {
	return &execCVDGroupCommandHandler{
		Config:  c,
		OM:      om,
		Command: command,
	}
}

func (h *execCVDGroupCommandHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	opts := ExecCVDGroupCommandActionOpts{
		Command:          h.Command,
		Selector:         cvd.GroupSelector{Name: group},
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewExecCVDGroupCommandAction(opts).Run()
}

type execCVDInstanceCommandHandler struct {
	Config  Config
	OM      OperationManager
	Command execCvdInstanceCommand
}

func newExecCVDInstanceCommandHandler(c Config, om OperationManager, command execCvdInstanceCommand) *execCVDInstanceCommandHandler {
	return &execCVDInstanceCommandHandler{
		Config:  c,
		OM:      om,
		Command: command,
	}
}

func (h *execCVDInstanceCommandHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := ExecCVDInstanceCommandActionOpts{
		Command:          h.Command,
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewExecCVDInstanceCommandAction(opts).Run()
}

type createSnapshotHandler struct {
	Config Config
	OM     OperationManager
}

func newCreateSnapshotHandler(c Config, om OperationManager) *createSnapshotHandler {
	return &createSnapshotHandler{Config: c, OM: om}
}

func (h *createSnapshotHandler) Handle(r *http.Request) (interface{}, error) {
	req := &apiv1.CreateSnapshotRequest{}
	err := json.NewDecoder(r.Body).Decode(req)
	if err != nil {
		return nil, operator.NewBadRequestError("malformed JSON in request", err)
	}
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := CreateSnapshotActionOpts{
		Request:          req,
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		Paths:            h.Config.Paths,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewCreateSnapshotAction(opts).Run()
}

type listScreenRecordingsHandler struct {
	Config Config
}

func newListScreenRecordingsHandler(c Config) *listScreenRecordingsHandler {
	return &listScreenRecordingsHandler{Config: c}
}

func (h *listScreenRecordingsHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := ListScreenRecordingsActionOpts{
		Selector:    cvd.InstanceSelector{GroupName: group, Name: name},
		ExecContext: exec.CommandContext,
	}
	return NewListScreenRecordingsAction(opts).Run()
}

type listEventDevicesHandler struct {
	Config Config
}

func newListEventDevicesHandler(c Config) *listEventDevicesHandler {
	return &listEventDevicesHandler{Config: c}
}

func (h *listEventDevicesHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := ListEventDevicesActionOpts{
		Selector:    cvd.InstanceSelector{GroupName: group, Name: name},
		ExecContext: exec.CommandContext,
	}
	return NewListEventDevicesAction(opts).Run()
}

type injectInputEventsHandler struct {
	Config Config
	OM     OperationManager
}

func newInjectInputEventsHandler(c Config, om OperationManager) *injectInputEventsHandler {
	return &injectInputEventsHandler{Config: c, OM: om}
}

func (h *injectInputEventsHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	deviceName := vars["device_name"]
	deviceName = strings.TrimSuffix(deviceName, "/")

	tempFile, err := saveTempEventsFile(r)
	if err != nil {
		return nil, err
	}

	opts := InjectInputEventsActionOpts{
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		DeviceName:       deviceName,
		EventsFilePath:   tempFile,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	res, err := NewInjectInputEventsAction(opts).Run()
	if err != nil {
		os.Remove(tempFile)
		return nil, err
	}
	return res, nil
}

func saveTempEventsFile(r *http.Request) (string, error) {
	if r.Body == nil {
		return "", operator.NewBadRequestError("empty request body", nil)
	}

	mediaType, _, _ := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if mediaType != "multipart/form-data" {
		return "", operator.NewBadRequestError("Content-Type must be multipart/form-data", nil)
	}

	if err := r.ParseMultipartForm(1 << 14 /*16KB*/); err != nil {
		return "", operator.NewBadRequestError("Invalid multipart form request", err)
	}
	if r.MultipartForm != nil {
		defer r.MultipartForm.RemoveAll()
	}

	file, fHeader, err := r.FormFile("file")
	if err != nil {
		return "", operator.NewBadRequestError("missing events file in multipart form request", nil)
	}
	defer file.Close()

	if fHeader.Size == 0 {
		return "", operator.NewBadRequestError("empty events file in request", nil)
	}

	tempFile, err := os.CreateTemp("", "cvd_events_*.bin")
	if err != nil {
		return "", operator.NewInternalError("failed to create temporary events file", err)
	}
	defer tempFile.Close()

	if _, err := io.Copy(tempFile, file); err != nil {
		os.Remove(tempFile.Name())
		return "", operator.NewInternalError("failed to write temporary events file", err)
	}

	return tempFile.Name(), nil
}

type getScreenRecordingHandler struct {
	Config Config
}

func (h *getScreenRecordingHandler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	recording := vars["recording_name"]
	opts := GetScreenRecordingActionOpts{
		Selector:    cvd.InstanceSelector{GroupName: group, Name: name},
		Recording:   recording,
		ExecContext: exec.CommandContext,
		Writer:      w,
		Request:     r,
	}
	NewGetScreenRecordingAction(opts).Run()
}

type displayAddHandler struct {
	Config Config
	OM     OperationManager
}

func newCreateDisplayAddHandler(c Config, om OperationManager) *displayAddHandler {
	return &displayAddHandler{Config: c, OM: om}
}

func (h *displayAddHandler) Handle(r *http.Request) (interface{}, error) {
	req := &apiv1.DisplayAddRequest{}
	err := json.NewDecoder(r.Body).Decode(req)
	if err != nil {
		return nil, operator.NewBadRequestError("malformed DisplayAddRequest JSON in request", err)
	}

	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := DisplayAddActionOpts{
		Request:          req,
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		Paths:            h.Config.Paths,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewDisplayAddAction(opts).Run()
}

type displayListHandler struct {
	Config Config
	OM     OperationManager
}

func newCreateDisplayListHandler(c Config, om OperationManager) *displayListHandler {
	return &displayListHandler{Config: c, OM: om}
}

func (h *displayListHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := DisplayListActionOpts{
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		Paths:            h.Config.Paths,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewDisplayListAction(opts).Run()
}

type displayRemoveHandler struct {
	Config Config
	OM     OperationManager
}

func newCreateDisplayRemoveHandler(c Config, om OperationManager) *displayRemoveHandler {
	return &displayRemoveHandler{Config: c, OM: om}
}

func (h *displayRemoveHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]

	displayNumberStr := vars["displayNumber"]
	displayNumber, err := strconv.Atoi(displayNumberStr)
	if err != nil {
		return nil, operator.NewBadRequestError("invalid display number", err)
	}

	opts := DisplayRemoveActionOpts{
		DisplayNumber:    displayNumber,
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		Paths:            h.Config.Paths,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewDisplayRemoveAction(opts).Run()
}

type displayScreenshotHandler struct {
	Config Config
	OM     OperationManager
}

func newCreateDisplayScreenshotHandler(c Config, om OperationManager) *displayScreenshotHandler {
	return &displayScreenshotHandler{Config: c, OM: om}
}

func (h *displayScreenshotHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]

	displayNumberStr := vars["displayNumber"]
	displayNumber, err := strconv.Atoi(displayNumberStr)
	if err != nil {
		return nil, operator.NewBadRequestError("invalid display number", err)
	}

	req := &apiv1.DisplayScreenshotRequest{
		DisplayNumber: displayNumber,
	}
	opts := DisplayScreenshotActionOpts{
		Request:          req,
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		Paths:            h.Config.Paths,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewDisplayScreenshotAction(opts).Run()
}

type startCVDInstanceHandler struct {
	Config Config
	OM     OperationManager
}

func newStartCVDInstanceHandler(c Config, om OperationManager) *startCVDInstanceHandler {
	return &startCVDInstanceHandler{Config: c, OM: om}
}

func (h *startCVDInstanceHandler) Handle(r *http.Request) (interface{}, error) {
	req := &apiv1.StartCVDRequest{}
	err := json.NewDecoder(r.Body).Decode(req)
	if err != nil {
		return nil, operator.NewBadRequestError("Malformed JSON in request", err)
	}
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	opts := StartCVDInstanceActionOpts{
		Request:          req,
		Selector:         cvd.InstanceSelector{GroupName: group, Name: name},
		Paths:            h.Config.Paths,
		OperationManager: h.OM,
		ExecContext:      exec.CommandContext,
	}
	return NewStartCVDInstanceAction(opts).Run()
}

type getCVDLogsHandler struct {
	Config Config
}

func (h *getCVDLogsHandler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	log.Println("request:", r.Method, r.URL.Path)
	vars := mux.Vars(r)
	group := vars["group"]
	name := vars["name"]
	logsDir, err := CVDLogsDir(exec.CommandContext, group, name)
	if err != nil {
		log.Printf("request %q failed with error: %v", r.Method+" "+r.URL.Path, err)
		appErr, ok := err.(*operator.AppError)
		if ok {
			w.WriteHeader(appErr.StatusCode)
		} else {
			w.WriteHeader(http.StatusInternalServerError)
		}
		return
	}
	sp := fmt.Sprintf("/cvds/%s/%s/logs", group, name)
	handler := http.StripPrefix(sp, http.FileServer(http.Dir(logsDir)))
	handler.ServeHTTP(w, r)
}

type listOperationsHandler struct {
	om OperationManager
}

func (h *listOperationsHandler) Handle(r *http.Request) (interface{}, error) {
	operations := h.om.ListRunning()
	res := &apiv1.ListOperationsResponse{
		Operations: operations,
	}
	return res, nil
}

type getOperationHandler struct {
	om OperationManager
}

func (h *getOperationHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	name := vars["name"]
	op, err := h.om.Get(name)
	if err != nil {
		var resErr error
		if _, ok := err.(NotFoundOperationError); ok {
			resErr = operator.NewNotFoundError("Operation not found", err)
		} else {
			resErr = operator.NewInternalError("Unexpected get operation error", err)
		}
		return nil, resErr
	}
	return op, nil
}

type getOperationResultHandler struct {
	om OperationManager
}

// GetOperationResult godoc
//
//	@Summary		Get operation result
//	@Description	The returned object varies depending on the type of the operation
//	@Produce		json
//	@Param			name	path		string		true	"Operation name"
//	@Success		200		{object}	interface{}	"The returned object varies depending on the type of the operation"
//	@Router			/operations/{name}/result [get]
func (h *getOperationResultHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	name := vars["name"]
	res, err := h.om.GetResult(name)
	if err != nil {
		var resErr error
		if _, ok := err.(NotFoundOperationError); ok {
			resErr = operator.NewNotFoundError("Operation not found", err)
		} else if _, ok := err.(OperationNotDoneError); ok {
			resErr = operator.NewNotFoundError("Operation not done", err)
		} else {
			resErr = operator.NewInternalError("Unexpected get operation error", err)
		}
		return nil, resErr
	}
	if res.Error != nil {
		return nil, res.Error
	}
	return res.Value, nil
}

type waitOperationHandler struct {
	om           OperationManager
	waitDuration time.Duration
}

func (h *waitOperationHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	name := vars["name"]
	res, err := h.om.Wait(name, h.waitDuration)
	if err != nil {
		var resErr error
		if _, ok := err.(NotFoundOperationError); ok {
			resErr = operator.NewNotFoundError("Operation not found", err)
		} else if _, ok := err.(*OperationWaitTimeoutError); ok {
			resErr = operator.NewServiceUnavailableError("Wait for operation timed out", err)
		} else {
			resErr = operator.NewInternalError("Unexpected get operation error", err)
		}
		return nil, resErr
	}
	if res.Error != nil {
		return nil, res.Error
	}
	return res.Value, nil
}

type createCVDBugReportHandler struct {
	Config Config
	OM     OperationManager
}

func newCreateCVDBugReportHandler(c Config, om OperationManager) *createCVDBugReportHandler {
	return &createCVDBugReportHandler{
		Config: c,
		OM:     om,
	}
}

func (h *createCVDBugReportHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	includeADBBugreport := false
	if _, ok := r.URL.Query()[URLQueryKeyIncludeAdbBugReport]; ok {
		includeADBBugreport = r.URL.Query().Get(URLQueryKeyIncludeAdbBugReport) != "false"
	}
	opts := CreateCVDBugReportActionOpts{
		Group:               vars["group"],
		IncludeADBBugreport: includeADBBugreport,
		Paths:               h.Config.Paths,
		OperationManager:    h.OM,
		ExecContext:         exec.CommandContext,
		UUIDGen:             func() string { return uuid.New().String() },
	}
	return NewCreateCVDBugReportAction(opts).Run()
}

type downloadCVDBugReportHandler struct {
	Config Config
}

func (h *downloadCVDBugReportHandler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	log.Printf("handling request(%p) started %s %s", r, r.Method, r.URL.Path)
	defer log.Printf("handling request(%p) ended", r)
	vars := mux.Vars(r)
	id := vars["uuid"]
	if err := uuid.Validate(id); err != nil {
		log.Printf("request %q failed with error: %v", r.Method+" "+r.URL.Path, err)
		replyJSONErr(w, err)
		return
	}
	filename := filepath.Join(h.Config.Paths.CVDBugReportsDir, id, BugReportZipFileName)
	http.ServeFile(w, r, filename)
}

type deleteCVDBugReportHandler struct {
	Config Config
}

func (h *deleteCVDBugReportHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	id := vars["uuid"]
	if err := uuid.Validate(id); err != nil {
		return nil, err
	}
	dirName := filepath.Join(h.Config.Paths.CVDBugReportsDir, id)
	err := os.RemoveAll(dirName)
	return nil, err
}

type deleteSnapshotHandler struct {
	Config Config
	OM     OperationManager
}

func (h *deleteSnapshotHandler) Handle(r *http.Request) (interface{}, error) {
	vars := mux.Vars(r)
	id := vars["id"]
	if err := ValidateSnapshotID(id); err != nil {
		return nil, operator.NewBadRequestError("invalid request", err)
	}
	op := h.OM.New()
	go func() {
		dir := filepath.Join(h.Config.Paths.SnapshotsRootDir, id)
		result := &OperationResult{}
		result.Error = os.RemoveAll(dir)
		if err := h.OM.Complete(op.Name, result); err != nil {
			log.Printf("error completing operation %q: %v\n", op.Name, err)
		}
	}()
	return op, nil
}

type uploadUserArtifactHandler struct {
	m UserArtifactsManager
}

func parseFormValueInt(r *http.Request, key string) (int64, error) {
	valueRaw := r.FormValue(key)
	value, err := strconv.ParseInt(valueRaw, 10, 64)
	if err != nil {
		return -1, operator.NewBadRequestError(fmt.Sprintf("Invalid %s form field value: %q", key, valueRaw), err)
	}
	return value, nil
}

func (h *uploadUserArtifactHandler) Handle(r *http.Request) (interface{}, error) {
	if err := r.ParseMultipartForm(0); err != nil {
		if err == multipart.ErrMessageTooLarge {
			return nil, &operator.AppError{
				StatusCode: http.StatusInsufficientStorage,
				Err:        err,
			}
		}
		return nil, operator.NewBadRequestError("Invalid multipart form request", err)
	}
	defer r.MultipartForm.RemoveAll()
	f, fheader, err := r.FormFile("file")
	if err != nil {
		return nil, err
	}
	defer f.Close()
	chunkOffsetBytes, err := parseFormValueInt(r, "chunk_offset_bytes")
	if err != nil {
		return nil, err
	}
	fileSizeBytes, err := parseFormValueInt(r, "file_size_bytes")
	if err != nil {
		return nil, err
	}
	chunk := UserArtifactChunk{
		File:          f,
		Name:          fheader.Filename,
		OffsetBytes:   chunkOffsetBytes,
		SizeBytes:     fheader.Size,
		FileSizeBytes: fileSizeBytes,
	}
	checksum := mux.Vars(r)["checksum"]
	if err := ValidateUserArtifactChecksum(checksum); err != nil {
		return nil, err
	}
	return nil, h.m.UpdateArtifact(checksum, chunk)
}

type statUserArtifactHandler struct {
	m UserArtifactsManager
}

func (h *statUserArtifactHandler) Handle(r *http.Request) (interface{}, error) {
	checksum := mux.Vars(r)["checksum"]
	if err := ValidateUserArtifactChecksum(checksum); err != nil {
		return nil, err
	}
	return h.m.StatArtifact(checksum)
}

type extractUserArtifactHandler struct {
	om  OperationManager
	uam UserArtifactsManager
}

func (h *extractUserArtifactHandler) Handle(r *http.Request) (interface{}, error) {
	checksum := mux.Vars(r)["checksum"]
	if err := ValidateUserArtifactChecksum(checksum); err != nil {
		return nil, err
	}
	op := h.om.New()
	go func() {
		err := h.uam.ExtractArtifact(checksum)
		if opErr := h.om.Complete(op.Name, &OperationResult{Error: err}); opErr != nil {
			log.Printf("error completing operation %q: %v\n", op.Name, opErr)
		}
	}()
	return op, nil
}

type createImageDirectoryHandler struct {
	idm ImageDirectoriesManager
	om  OperationManager
}

func (h *createImageDirectoryHandler) Handle(r *http.Request) (interface{}, error) {
	op := h.om.New()
	go func() {
		result := &OperationResult{}
		dir, err := h.idm.CreateImageDirectory()
		result.Value = &apiv1.CreateImageDirectoryResponse{ID: dir}
		result.Error = err
		if err := h.om.Complete(op.Name, result); err != nil {
			log.Printf("error completing operation %q: %v\n", op.Name, err)
		}
	}()
	return op, nil
}

type listImageDirectoriesHandler struct {
	idm ImageDirectoriesManager
}

func (h *listImageDirectoriesHandler) Handle(r *http.Request) (interface{}, error) {
	dirs, err := h.idm.ListImageDirectories()
	if err != nil {
		return nil, err
	}
	imageDirs := []apiv1.ImageDirectory{}
	for _, dir := range dirs {
		imageDirs = append(imageDirs, apiv1.ImageDirectory{ID: dir})
	}
	return apiv1.ListImageDirectoriesResponse{ImageDirs: imageDirs}, nil
}

type updateImageDirectoryHandler struct {
	idm  ImageDirectoriesManager
	om   OperationManager
	uadr UserArtifactsDirResolver
}

func (h *updateImageDirectoryHandler) Handle(r *http.Request) (interface{}, error) {
	req := &apiv1.UpdateImageDirectoryRequest{}
	if err := json.NewDecoder(r.Body).Decode(req); err != nil {
		return nil, operator.NewBadRequestError("Malformed JSON in request", err)
	}
	if err := ValidateUserArtifactChecksum(req.UserArtifactChecksum); err != nil {
		return nil, err
	}
	dir := h.uadr.ExtractedArtifactPath(req.UserArtifactChecksum)
	if exists, err := dirExists(dir); err != nil {
		return nil, fmt.Errorf("failed to check existence of directory: %w", err)
	} else if !exists {
		dir = h.uadr.UpdatedArtifactPath(req.UserArtifactChecksum)
	}
	op := h.om.New()
	id := mux.Vars(r)["id"]
	go func() {
		err := h.idm.UpdateImageDirectory(id, dir)
		if err := h.om.Complete(op.Name, &OperationResult{Error: err}); err != nil {
			log.Printf("error completing operation %q: %v\n", op.Name, err)
		}
	}()
	return op, nil
}

type deleteImageDirectoryHandler struct {
	idm ImageDirectoriesManager
	om  OperationManager
}

func (h *deleteImageDirectoryHandler) Handle(r *http.Request) (interface{}, error) {
	op := h.om.New()
	id := mux.Vars(r)["id"]
	go func() {
		err := h.idm.DeleteImageDirectory(id)
		if err := h.om.Complete(op.Name, &OperationResult{Error: err}); err != nil {
			log.Printf("error completing operation %q: %v\n", op.Name, err)
		}
	}()
	return op, nil
}

type resetCVDHandler struct {
	om OperationManager
}

func (h *resetCVDHandler) Handle(r *http.Request) (interface{}, error) {
	opts := ResetCVDActionOpts{
		OperationManager: h.om,
		ExecContext:      exec.CommandContext,
	}
	return NewResetCVDAction(opts).Run()
}

type getDebugVariablesHandler struct {
	m *debug.VariablesManager
}

func (h *getDebugVariablesHandler) Handle(r *http.Request) (interface{}, error) {
	return h.m.GetVariables(), nil
}

func okHandler() http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
	})
}

func getFetchCredentials(config BuildAPICredentialsConfig, r *http.Request) cvd.FetchCredentials {
	accessToken := r.Header.Get(HeaderBuildAPICreds)
	if accessToken != "" {
		log.Println("fetch credentials: using end user credentials")
		return cvd.FetchCredentials{
			AccessTokenCredentials: cvd.AccessTokenCredentials{
				AccessToken:   accessToken,
				UserProjectID: r.Header.Get(HeaderUserProject),
			},
		}
	}
	if config.UseGCEMetadata {
		log.Println("fetch credentials: using gce service account credentials")
		return cvd.FetchCredentials{
			UseGCEServiceAccountCredentials: true,
		}
	}
	log.Println("fetch credentials: using no credentials")
	return cvd.FetchCredentials{}
}
