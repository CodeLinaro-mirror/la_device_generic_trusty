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

//! Default implementation of the IVmCapabilitiesService AIDL interface.

use android_hardware_virtualization_capabilities_capabilities_service::aidl::android::hardware::virtualization::capabilities::IVmCapabilitiesService::IVmCapabilitiesService;
use binder::{Interface, ParcelFileDescriptor};
use log::{debug, error, info};
use std::fs::File;
use std::os::fd::AsRawFd;

/// Default implementation of IVmCapabilitiesService
pub struct VmCapabilitiesService {}

impl VmCapabilitiesService {
    pub fn init() -> VmCapabilitiesService {
        VmCapabilitiesService {}
    }
}

impl Interface for VmCapabilitiesService {}

const PKVM_DMA_BUF_HEAP_DEV: &str = "/dev/pkvm_dma_buf_heap";
// TODO: either document where this constant comes from or bindgen it
const PKVM_VENDOR_IOCTL_ENABLE_SMC: libc::c_ulong = 0xC0045000;

const EXPECTED_TEE_SERVICES: [&str; 1] = ["vendor.memshare_tee_service"];

impl IVmCapabilitiesService for VmCapabilitiesService {
    fn grantAccessToVendorTeeServices(
        &self,
        vm_fd: &ParcelFileDescriptor,
        tee_services: &[String],
    ) -> binder::Result<()> {
        debug!("received {vm_fd:?} {tee_services:?}");

        if tee_services.len() != EXPECTED_TEE_SERVICES.len()
            || !tee_services.iter().all(|s| EXPECTED_TEE_SERVICES.contains(&s.as_str()))
        {
            error!("Requested tee_services ({tee_services:?}) do not match expected ({EXPECTED_TEE_SERVICES:?})");
            return Err(binder::Status::new_service_specific_error(-1, None));
        }

        let pkvm_vendor_fd = File::open(PKVM_DMA_BUF_HEAP_DEV).map_err(|e| {
            error!("Failed to open {:?}: {e:?}", PKVM_DMA_BUF_HEAP_DEV);
            binder::Status::new_service_specific_error(e.raw_os_error().unwrap_or(-1), None)
        })?;

        // SAFETY: The `PKVM_VENDOR_IOCTL_ENABLE_SMC` ioctl takes a file descriptor by value
        // as its argument, so no pointers to memory are passed. Both `pkvm_vendor_fd`
        // and `vm_fd` are valid, open file descriptors whose lifetimes outlive this call.
        let ret = unsafe {
            libc::ioctl(
                pkvm_vendor_fd.as_raw_fd(),
                PKVM_VENDOR_IOCTL_ENABLE_SMC as _,
                vm_fd.as_raw_fd(),
            )
        };

        if ret < 0 {
            error!("PKVM_VENDOR_IOCTL_ENABLE_SMC ioctl failed!");
            let err = std::io::Error::last_os_error();
            return Err(binder::Status::new_service_specific_error(
                err.raw_os_error().unwrap_or(-1),
                None,
            ));
        }

        info!("successfully enabled SMC forwarding for pkvm vendor module!");

        Ok(())
    }
}
