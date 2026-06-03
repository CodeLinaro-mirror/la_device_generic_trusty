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

#include <aidl/android/hardware/security/see/hwcrypto/CryptoOperation.h>
#include <aidl/android/hardware/security/see/hwcrypto/CryptoOperationResult.h>
#include <aidl/android/hardware/security/see/hwcrypto/CryptoOperationSet.h>
#include <aidl/android/hardware/security/see/hwcrypto/ICryptoOperationContext.h>
#include <aidl/android/hardware/security/see/hwcrypto/IHwCryptoKey.h>
#include <aidl/android/hardware/security/see/hwcrypto/IHwCryptoOperations.h>
#include <aidl/android/hardware/security/see/hwcrypto/ext/IMemShareContext.h>
#include <aidl/android/hardware/security/see/hwcrypto/types/MemoryBufferReference.h>
#include <aidl/android/hardware/security/see/hwcrypto/types/OperationData.h>
#include <aidl/android/trusty/membuf/IMemoryBufferShare.h>
#include <aidl/android/trusty/membuf/MemoryBufferToken.h>
#include <aidl/android/trusty/membuf/ShareMemoryBufferResult.h>
#include <android-base/logging.h>
#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_rpc.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/dma-heap.h>
#include <sys/auxv.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define HW_CRYPTO_SERVICE_NAME "android.hardware.security.see.hwcrypto.IHwCryptoKey/drm"
#define ACCESSOR_SERVICE_NAME "android.os.IAccessor/IHwCryptoKey/drm"
#define MEMSHARE_SERVICE_NAME "android.trusty.membuf.IMemoryBufferShare/hwcrypto"

using aidl::android::hardware::security::see::hwcrypto::CryptoOperation;
using aidl::android::hardware::security::see::hwcrypto::CryptoOperationResult;
using aidl::android::hardware::security::see::hwcrypto::CryptoOperationSet;
using aidl::android::hardware::security::see::hwcrypto::ICryptoOperationContext;
using aidl::android::hardware::security::see::hwcrypto::IHwCryptoKey;
using aidl::android::hardware::security::see::hwcrypto::IHwCryptoOperations;
using aidl::android::hardware::security::see::hwcrypto::ext::IMemShareContext;
using aidl::android::hardware::security::see::hwcrypto::types::MemoryBufferReference;
using aidl::android::hardware::security::see::hwcrypto::types::OperationData;
using aidl::android::trusty::membuf::IMemoryBufferShare;
using aidl::android::trusty::membuf::MemoryBufferToken;
using aidl::android::trusty::membuf::ShareMemoryBufferResult;
using aidl::android::trusty::membuf::IMemoryBufferShare::HOST_BUFFER;
using aidl::android::trusty::membuf::IMemoryBufferShare::SECURE_DISPLAY_FRAME_BUFFER;

class HwCryptoMemshareTest : public ::testing::Test {
  protected:
    static ABinderRpc_Accessor* getHwCryptoAccessor(const char* /*instance*/, void* /*cookie*/) {
        AIBinder* accessorPtr = AServiceManager_checkService(ACCESSOR_SERVICE_NAME);
        if (!accessorPtr) return nullptr;
        return ABinderRpc_Accessor_fromBinder(HW_CRYPTO_SERVICE_NAME, accessorPtr);
    }

    std::shared_ptr<IHwCryptoKey> getHwCryptoService() {
        static const char* services[] = {HW_CRYPTO_SERVICE_NAME};
        static ABinderRpc_AccessorProvider* provider =
            ABinderRpc_registerAccessorProvider(getHwCryptoAccessor, services, 1, nullptr, nullptr);
        (void)provider;

        ndk::SpAIBinder binder(AServiceManager_waitForService(HW_CRYPTO_SERVICE_NAME));
        if (!binder.get()) return nullptr;
        return IHwCryptoKey::fromBinder(binder);
    }

    void SetUp() override {
        ndk::SpAIBinder membufBinder(AServiceManager_checkService(MEMSHARE_SERVICE_NAME));
        if (!membufBinder.get()) {
            GTEST_SKIP() << "Service " << MEMSHARE_SERVICE_NAME << " not available";
        }
        mMemSharing = IMemoryBufferShare::fromBinder(membufBinder);

        ndk::SpAIBinder accessorBinder(AServiceManager_checkService(ACCESSOR_SERVICE_NAME));
        if (!accessorBinder.get()) {
            GTEST_SKIP() << "Accessor " << ACCESSOR_SERVICE_NAME << " not available";
        }

        mHwCryptoKey = getHwCryptoService();
        ASSERT_TRUE(mHwCryptoKey) << "Service " << HW_CRYPTO_SERVICE_NAME << " not available";

        ndk::SpAIBinder keyBinder = mHwCryptoKey->asBinder();
        AIBinder* extBinderPtr = nullptr;
        if (AIBinder_getExtension(keyBinder.get(), &extBinderPtr) != STATUS_OK || !extBinderPtr) {
            GTEST_SKIP() << "IMemShareContext extension not available";
        }
        ndk::SpAIBinder extBinder(extBinderPtr);
        mMemshareContext = IMemShareContext::fromBinder(extBinder);
        ASSERT_TRUE(mMemshareContext) << "Failed to get IMemShareContext";
    }

    int allocate_buffer(size_t size, const char* device_name) {
        int dma_heap_fd = open(device_name, O_RDONLY | O_CLOEXEC);
        if (dma_heap_fd < 0) return -1;

        size_t aligned = 0;
        size_t alignment = getauxval(AT_PAGESZ);
        if (size % alignment == 0) {
            aligned = size;
        } else {
            if (__builtin_add_overflow(size / alignment, 1, &aligned)) {
                close(dma_heap_fd);
                return -1;
            }
            if (__builtin_mul_overflow(aligned, alignment, &aligned)) {
                close(dma_heap_fd);
                return -1;
            }
        }

        struct dma_heap_allocation_data allocation_request = {
            .len = aligned,
            .fd_flags = O_RDWR | O_CLOEXEC,
        };
        if (ioctl(dma_heap_fd, DMA_HEAP_IOCTL_ALLOC, &allocation_request) < 0) {
            close(dma_heap_fd);
            return -1;
        }
        close(dma_heap_fd);
        return allocation_request.fd;
    }

    std::shared_ptr<IMemoryBufferShare> mMemSharing;
    std::shared_ptr<IHwCryptoKey> mHwCryptoKey;
    std::shared_ptr<IMemShareContext> mMemshareContext;
    const char* kSharedBufferHeap = "/dev/dma_heap/system";
    const char* kSecureBufferHeap = "/dev/dma_heap/pkvm_dma_buf_heap";
    static constexpr size_t kBufferSize = 4096;
};

TEST_F(HwCryptoMemshareTest, MemshareSystemHeap) {
    int shared_mem = allocate_buffer(kBufferSize, kSharedBufferHeap);
    ASSERT_GE(shared_mem, 0) << "Failed to allocate shared memory from " << kSharedBufferHeap;

    void* mapped_shared =
        mmap(NULL, kBufferSize, PROT_READ | PROT_WRITE, MAP_SHARED, shared_mem, 0);
    ASSERT_NE(mapped_shared, MAP_FAILED) << "mmap shared failed";
    uint8_t input_data[5] = {1, 2, 3, 4, 5};
    memcpy(mapped_shared, input_data, 5);
    munmap(mapped_shared, kBufferSize);

    int sec_mem = allocate_buffer(kBufferSize, kSharedBufferHeap);
    ASSERT_GE(sec_mem, 0) << "Failed to allocate secure memory from " << kSharedBufferHeap;
    int sec_mem_dup = dup(sec_mem);
    ASSERT_GE(sec_mem_dup, 0) << "Failed to dup secure memory";

    ndk::ScopedFileDescriptor shared_pfd(shared_mem);
    ndk::ScopedFileDescriptor sec_pfd(sec_mem);

    ShareMemoryBufferResult shared_ctx_res;
    auto status =
        mMemSharing->shareMemoryBuffer(shared_pfd, kBufferSize, HOST_BUFFER, &shared_ctx_res);
    ASSERT_TRUE(status.isOk()) << "shareMemoryBuffer shared failed: " << status.getMessage();
    ASSERT_NE(shared_ctx_res.context, nullptr);

    MemoryBufferToken shared_token;
    status = shared_ctx_res.context->getPortableToken(&shared_token);
    ASSERT_TRUE(status.isOk()) << "getPortableToken shared failed: " << status.getMessage();

    ShareMemoryBufferResult sec_ctx_res;
    status = mMemSharing->shareMemoryBuffer(sec_pfd, kBufferSize, HOST_BUFFER, &sec_ctx_res);
    ASSERT_TRUE(status.isOk()) << "shareMemoryBuffer sec failed: " << status.getMessage();
    ASSERT_NE(sec_ctx_res.context, nullptr);

    MemoryBufferToken sec_token;
    status = sec_ctx_res.context->getPortableToken(&sec_token);
    ASSERT_TRUE(status.isOk()) << "getPortableToken sec failed: " << status.getMessage();

    std::shared_ptr<ICryptoOperationContext> hwcrypto_ctx;
    status = mMemshareContext->createContext(shared_token.token, kBufferSize, sec_token.token,
                                             kBufferSize, &hwcrypto_ctx);
    ASSERT_TRUE(status.isOk()) << "createContext failed: " << status.getMessage();
    ASSERT_NE(hwcrypto_ctx, nullptr);

    std::vector<CryptoOperation> cmds;

    MemoryBufferReference data_out_ref;
    data_out_ref.startOffset = 0;
    data_out_ref.sizeBytes = 100;
    cmds.push_back(CryptoOperation::make<CryptoOperation::dataOutput>(
        OperationData::make<OperationData::memoryBufferReference>(std::move(data_out_ref))));

    MemoryBufferReference data_in_ref;
    data_in_ref.startOffset = 0;
    data_in_ref.sizeBytes = 10;
    cmds.push_back(CryptoOperation::make<CryptoOperation::copyData>(
        OperationData::make<OperationData::memoryBufferReference>(std::move(data_in_ref))));

    cmds.push_back(CryptoOperation::make<CryptoOperation::destroyContext>(std::nullopt));

    CryptoOperationSet crypto_op_set;
    crypto_op_set.context = hwcrypto_ctx;
    crypto_op_set.operations = std::move(cmds);

    std::vector<CryptoOperationSet> crypto_sets;
    crypto_sets.push_back(std::move(crypto_op_set));

    std::shared_ptr<IHwCryptoOperations> hw_crypto;
    status = mHwCryptoKey->getHwCryptoOperations(&hw_crypto);
    ASSERT_TRUE(status.isOk()) << "getHwCryptoOperations failed: " << status.getMessage();
    ASSERT_NE(hw_crypto, nullptr);

    std::vector<CryptoOperationResult> crypto_results;
    status = hw_crypto->processCommandList(&crypto_sets, &crypto_results);
    ASSERT_TRUE(status.isOk()) << "processCommandList failed: " << status.getMessage();

    void* mapped_output = mmap(NULL, kBufferSize, PROT_READ, MAP_SHARED, sec_mem_dup, 0);
    ASSERT_NE(mapped_output, MAP_FAILED) << "mmap output failed";
    uint8_t* out_ptr = static_cast<uint8_t*>(mapped_output);
    EXPECT_EQ(out_ptr[0], 1);
    EXPECT_EQ(out_ptr[1], 2);
    EXPECT_EQ(out_ptr[2], 3);
    EXPECT_EQ(out_ptr[3], 4);
    EXPECT_EQ(out_ptr[4], 5);
    munmap(mapped_output, kBufferSize);
    close(sec_mem_dup);

    int32_t release_res;
    shared_ctx_res.context->releaseMemoryBufferContext(&release_res);
    sec_ctx_res.context->releaseMemoryBufferContext(&release_res);
}

TEST_F(HwCryptoMemshareTest, MemshareSecureHeap) {
    int sec_mem = allocate_buffer(kBufferSize, kSecureBufferHeap);
    if (sec_mem < 0) {
        GTEST_SKIP() << "Secure heap " << kSecureBufferHeap << " not available";
    }
    int sec_mem_dup = dup(sec_mem);
    ASSERT_GE(sec_mem_dup, 0) << "Failed to dup secure memory";

    int shared_mem = allocate_buffer(kBufferSize, kSharedBufferHeap);
    ASSERT_GE(shared_mem, 0) << "Failed to allocate shared memory from " << kSharedBufferHeap;

    void* mapped_shared =
        mmap(NULL, kBufferSize, PROT_READ | PROT_WRITE, MAP_SHARED, shared_mem, 0);
    ASSERT_NE(mapped_shared, MAP_FAILED) << "mmap shared failed";
    uint8_t input_data[5] = {1, 2, 3, 4, 5};
    memcpy(mapped_shared, input_data, 5);
    munmap(mapped_shared, kBufferSize);

    ndk::ScopedFileDescriptor shared_pfd(shared_mem);
    ndk::ScopedFileDescriptor sec_pfd(sec_mem);

    ShareMemoryBufferResult shared_ctx_res;
    auto status =
        mMemSharing->shareMemoryBuffer(shared_pfd, kBufferSize, HOST_BUFFER, &shared_ctx_res);
    ASSERT_TRUE(status.isOk()) << "shareMemoryBuffer shared failed: " << status.getMessage();
    ASSERT_NE(shared_ctx_res.context, nullptr);

    MemoryBufferToken shared_token;
    status = shared_ctx_res.context->getPortableToken(&shared_token);
    ASSERT_TRUE(status.isOk()) << "getPortableToken shared failed: " << status.getMessage();

    ShareMemoryBufferResult sec_ctx_res;
    status = mMemSharing->shareMemoryBuffer(sec_pfd, kBufferSize, SECURE_DISPLAY_FRAME_BUFFER,
                                            &sec_ctx_res);
    ASSERT_TRUE(status.isOk()) << "shareMemoryBuffer sec failed: " << status.getMessage();
    ASSERT_NE(sec_ctx_res.context, nullptr);

    MemoryBufferToken sec_token;
    status = sec_ctx_res.context->getPortableToken(&sec_token);
    ASSERT_TRUE(status.isOk()) << "getPortableToken sec failed: " << status.getMessage();

    std::shared_ptr<ICryptoOperationContext> hwcrypto_ctx;
    status = mMemshareContext->createContext(shared_token.token, kBufferSize, sec_token.token,
                                             kBufferSize, &hwcrypto_ctx);
    ASSERT_TRUE(status.isOk()) << "createContext failed: " << status.getMessage();
    ASSERT_NE(hwcrypto_ctx, nullptr);

    std::vector<CryptoOperation> cmds;

    MemoryBufferReference data_out_ref;
    data_out_ref.startOffset = 0;
    data_out_ref.sizeBytes = 100;
    cmds.push_back(CryptoOperation::make<CryptoOperation::dataOutput>(
        OperationData::make<OperationData::memoryBufferReference>(std::move(data_out_ref))));

    MemoryBufferReference data_in_ref;
    data_in_ref.startOffset = 0;
    data_in_ref.sizeBytes = 10;
    cmds.push_back(CryptoOperation::make<CryptoOperation::copyData>(
        OperationData::make<OperationData::memoryBufferReference>(std::move(data_in_ref))));

    cmds.push_back(CryptoOperation::make<CryptoOperation::destroyContext>(std::nullopt));

    CryptoOperationSet crypto_op_set;
    crypto_op_set.context = hwcrypto_ctx;
    crypto_op_set.operations = std::move(cmds);

    std::vector<CryptoOperationSet> crypto_sets;
    crypto_sets.push_back(std::move(crypto_op_set));

    std::shared_ptr<IHwCryptoOperations> hw_crypto;
    status = mHwCryptoKey->getHwCryptoOperations(&hw_crypto);
    ASSERT_TRUE(status.isOk()) << "getHwCryptoOperations failed: " << status.getMessage();
    ASSERT_NE(hw_crypto, nullptr);

    std::vector<CryptoOperationResult> crypto_results;
    status = hw_crypto->processCommandList(&crypto_sets, &crypto_results);
    ASSERT_TRUE(status.isOk()) << "processCommandList failed: " << status.getMessage();

    int32_t release_res;
    shared_ctx_res.context->releaseMemoryBufferContext(&release_res);
    sec_ctx_res.context->releaseMemoryBufferContext(&release_res);
    close(sec_mem_dup);
}
