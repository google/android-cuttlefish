/*
 * Copyright (C) 2022 The Android Open Source Project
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
#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"

#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config_fragment.h"

namespace cuttlefish {

fruit::Component<fruit::Required<FastbootConfig>, FastbootConfigFragment>
FastbootConfigFragmentComponent() {
  return fruit::createComponent()
      .registerConstructor<FastbootConfigFragment(FastbootConfig&)>()
      .addMultibinding<ConfigFragment, FastbootConfigFragment>();
}

}  // namespace cuttlefish
