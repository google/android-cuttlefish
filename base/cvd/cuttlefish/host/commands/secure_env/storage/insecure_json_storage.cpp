//
// Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/secure_env/storage/insecure_json_storage.h"

#include <fcntl.h>
#include <stdint.h>
#include <sys/stat.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "json/value.h"
#include "json/writer.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/base64.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/host/commands/secure_env/storage/storage.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace secure_env {
namespace {

Result<Json::Value> ReadJson(const std::string& path) {
  std::string json = CF_EXPECT(ReadFileContents(path));
  return CF_EXPECT(ParseJson(json));
}

Result<void> WriteJson(const std::string& path, const Json::Value& root) {
  Json::StreamWriterBuilder builder;
  const std::string json = Json::writeString(builder, root);
  Fd fd = CF_EXPECT(Fd::Open(path, O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW,
                             S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH));
  CF_EXPECT(WriteExact(fd, json));
  return {};
}

}  // namespace

InsecureJsonStorage::InsecureJsonStorage(std::string path)
    : path_(std::move(path)) {}

bool InsecureJsonStorage::Exists() const { return ReadJson(path_).has_value(); }

Result<bool> InsecureJsonStorage::HasKey(const std::string& key) const {
  if (!FileHasContent(path_)) {
    return false;
  }
  return CF_EXPECT(ReadJson(path_)).isMember(key);
}

Result<ManagedStorageData> InsecureJsonStorage::Read(
    const std::string& key) const {
  auto root = CF_EXPECT(ReadJson(path_));
  CF_EXPECT(root.isMember(key), "Key: " << key << " not found in " << path_);

  std::vector<uint8_t> base64_buffer =
      CF_EXPECTF(DecodeBase64(root[key].asString()),
                 "Failed to decode base64 to read key '{}'", key);
  auto storage_data = CF_EXPECT(CreateStorageData(base64_buffer.size()));
  std::memcpy(storage_data->payload,
              reinterpret_cast<unsigned char*>(base64_buffer.data()),
              base64_buffer.size());
  return storage_data;
}

Result<void> InsecureJsonStorage::Write(const std::string& key,
                                        const StorageData& data) {
  Json::Value root;
  if (FileHasContent(path_)) {
    root = CF_EXPECT(ReadJson(path_));
  }

  root[key] = CF_EXPECTF(EncodeBase64(data.payload, data.size),
                         "Failed to encode base64 to write key '{}'", key);

  CF_EXPECT(WriteJson(path_, root));
  return {};
}

}  // namespace secure_env
}  // namespace cuttlefish
