/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "cuttlefish/host/libs/config/config_utils.h"

#include <gtest/gtest.h>
#include <stdlib.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include "android-base/file.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/result/assert.h"

namespace cuttlefish {
namespace {

class ScopedEnv {
 public:
  ScopedEnv(std::string name, std::optional<std::string> value)
      : name_(std::move(name)) {
    if (const char* old = std::getenv(name_.c_str()); old != nullptr) {
      old_value_ = old;
    }
    if (value.has_value()) {
      setenv(name_.c_str(), value->c_str(), 1);
    } else {
      unsetenv(name_.c_str());
    }
  }
  ~ScopedEnv() {
    if (old_value_.has_value()) {
      setenv(name_.c_str(), old_value_->c_str(), 1);
    } else {
      unsetenv(name_.c_str());
    }
  }

 private:
  std::string name_;
  std::optional<std::string> old_value_;
};

void WriteFakeHelper(const std::string& top, const std::string& body) {
  std::string bin_dir = top + "/build/soong/bin";
  CF_ASSERT(EnsureDirectoryExists(bin_dir));
  std::string helper = bin_dir + "/android_product_out";
  CF_ASSERT(WriteNewFile(helper, body));
  EXPECT_TRUE(MakeFileExecutable(helper));
}

TEST(ConfigUtilsTest, ResolveAndroidProductOutUsesHelper) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0');
  std::string top = temp_dir.path;
  std::string expected = top + "/out/target/product/vsoc_x86_64";
  WriteFakeHelper(top,
                  "#!/bin/sh\n"
                  "[ \"$TARGET_PRODUCT\" = \"cf_x86_64\" ] && echo \"" +
                      expected + "\"\n");

  std::unordered_map<std::string, std::string> envs = {
      {"ANDROID_BUILD_TOP", top},
      {"TARGET_PRODUCT", "cf_x86_64"},
  };
  EXPECT_EQ(ResolveAndroidProductOut(envs), expected);
}

TEST(ConfigUtilsTest, ResolveAndroidProductOutHandlesMissingAndFailure) {
  EXPECT_EQ(ResolveAndroidProductOut({{"ANDROID_BUILD_TOP", "/nonexistent"}}),
            std::nullopt);

  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0');
  std::string top = temp_dir.path;
  WriteFakeHelper(top, "#!/bin/sh\nexit 1\n");
  std::unordered_map<std::string, std::string> envs = {
      {"ANDROID_BUILD_TOP", top},
      {"TARGET_PRODUCT", "cf_x86_64"},
  };
  EXPECT_EQ(ResolveAndroidProductOut(envs), std::nullopt);
}

TEST(ConfigUtilsTest,
     DefaultGuestImagePathPrefersProductOutThenHelperThenHome) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0');
  std::string top = temp_dir.path;
  std::string expected = top + "/out/target/product/vsoc_x86_64";
  WriteFakeHelper(top,
                  "#!/bin/sh\n"
                  "[ \"$TARGET_PRODUCT\" = \"cf_x86_64\" ] && echo \"" +
                      expected + "\"\n");

  {
    ScopedEnv product_out("ANDROID_PRODUCT_OUT", "/from/env");
    ScopedEnv build_top("ANDROID_BUILD_TOP", top);
    ScopedEnv target_product("TARGET_PRODUCT", "cf_x86_64");
    EXPECT_EQ(DefaultGuestImagePath("/system.img"), "/from/env/system.img");
  }
  {
    ScopedEnv product_out("ANDROID_PRODUCT_OUT", std::nullopt);
    ScopedEnv build_top("ANDROID_BUILD_TOP", top);
    ScopedEnv target_product("TARGET_PRODUCT", "cf_x86_64");
    EXPECT_EQ(DefaultGuestImagePath("/system.img"), expected + "/system.img");
  }
  {
    ScopedEnv product_out("ANDROID_PRODUCT_OUT", std::nullopt);
    ScopedEnv build_top("ANDROID_BUILD_TOP", std::nullopt);
    ScopedEnv target_product("TARGET_PRODUCT", std::nullopt);
    ScopedEnv home("HOME", "/fake/home");
    EXPECT_EQ(DefaultGuestImagePath("/system.img"), "/fake/home/system.img");
  }
}

}  // namespace
}  // namespace cuttlefish
