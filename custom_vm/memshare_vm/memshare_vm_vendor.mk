# Copyright (C) 2025 The Android Open Source Project
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# This is the default set of packages to load the trusty memshare vm.
# It can be overridden by device-specific configuration.
PRODUCT_SOONG_NAMESPACES += \
    device/generic/trusty/custom_vm \

BOARD_SEPOLICY_DIRS += device/generic/trusty/custom_vm/sepolicy

TRUSTY_MEMSHARE_VM_PRODUCT_PACKAGES ?= \
	trusty_memshare_vm.elf.vendor \
	memshare_trusty_vm_launcher_vendor \
	trusty_memshare_vm_launcher.rc.vendor \
	trusty_memshare_vm_instance_id.vendor \
	trusty_memshare_vm_rpc_services.json.vendor \
	memshare_app.vendor \
	android.hardware.virtualization.capabilities.capabilities_service-memshare_vm \
	com.google.trusty.memshare_vm \
	vendor_trusty_vm_profiles.json \

PRODUCT_PACKAGES += $(TRUSTY_MEMSHARE_VM_PRODUCT_PACKAGES)

# By default, do not load any apex. In this case the memshare VM will not run
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    ro.boot.vendor.apex.com.google.trusty.memshare_vm=none
