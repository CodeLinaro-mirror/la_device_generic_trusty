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

#include <aidl/android/trusty/cmdprocessor/ICommandProcessor.h>
#include <aidl/android/trusty/membuf/IMemoryBufferShare.h>
#include <android-base/logging.h>
#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_rpc.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/dma-heap.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <unistd.h>

#define CMD_PROCESSOR_ACCESSOR_SERVICE_NAME "android.os.IAccessor/ICommandProcessor/memshare_vm"
#define CMD_PROCESSOR_SERVICE_NAME "android.trusty.cmdprocessor.ICommandProcessor/memshare_vm"
#define BUFF_SHARE_SERVICE_NAME "android.trusty.membuf.IMemoryBufferShare/memshare_vm"

using aidl::android::trusty::cmdprocessor::ICommandProcessor;
using aidl::android::trusty::cmdprocessor::MemoryBufferReference;
using aidl::android::trusty::membuf::IMemoryBufferShare;
using aidl::android::trusty::membuf::MemoryBufferToken;
using aidl::android::trusty::membuf::ShareMemoryBufferResult;
using aidl::android::trusty::membuf::IMemoryBufferShare::HOST_BUFFER;
using aidl::android::trusty::membuf::IMemoryBufferShare::SECURE_DISPLAY_FRAME_BUFFER;

class MemShareTest : public ::testing::Test {
  protected:
    void SetUp() override {
        // Check if required services are available without blocking
        ndk::SpAIBinder membufBinder(AServiceManager_checkService(BUFF_SHARE_SERVICE_NAME));
        if (!membufBinder.get()) {
            GTEST_SKIP() << "Service " << BUFF_SHARE_SERVICE_NAME << " not available";
        }
        mMemSharing = IMemoryBufferShare::fromBinder(membufBinder);

        ndk::SpAIBinder accessorBinder(
            AServiceManager_checkService(CMD_PROCESSOR_ACCESSOR_SERVICE_NAME));
        if (!accessorBinder.get()) {
            GTEST_SKIP() << "Accessor " << CMD_PROCESSOR_ACCESSOR_SERVICE_NAME << " not available";
        }

        mCmdProcessor = getCmdProcessorAccessor();
        ASSERT_TRUE(mCmdProcessor) << "Service " << CMD_PROCESSOR_SERVICE_NAME << " not available";
    }

    std::shared_ptr<IMemoryBufferShare> getMemShareBuffer() {
        ndk::SpAIBinder binder(AServiceManager_checkService(BUFF_SHARE_SERVICE_NAME));
        if (!binder.get()) return nullptr;
        return IMemoryBufferShare::fromBinder(binder);
    }

    static ABinderRpc_Accessor* getAccessor(const char* /*instance*/, void* /*cookie*/) {
        AIBinder* accessorPtr = AServiceManager_checkService(CMD_PROCESSOR_ACCESSOR_SERVICE_NAME);
        if (!accessorPtr) return nullptr;
        return ABinderRpc_Accessor_fromBinder(CMD_PROCESSOR_SERVICE_NAME, accessorPtr);
    }

    std::shared_ptr<ICommandProcessor> getCmdProcessorAccessor() {
        static const char* services[] = {CMD_PROCESSOR_SERVICE_NAME};
        static ABinderRpc_AccessorProvider* provider =
            ABinderRpc_registerAccessorProvider(getAccessor, services, 1, nullptr, nullptr);
        (void)provider;

        ndk::SpAIBinder binder(AServiceManager_checkService(CMD_PROCESSOR_SERVICE_NAME));
        if (!binder.get()) return nullptr;
        return ICommandProcessor::fromBinder(binder);
    }

    int allocate_buffer(size_t size, const char* device_name) {
        int dma_heap_fd = open(device_name, O_RDONLY | O_CLOEXEC);
        if (dma_heap_fd < 0) return -1;

        size_t aligned = 0;
        size_t alignment = getauxval(AT_PAGESZ);
        if (size % alignment == 0) {
            aligned = size;
        } else {
            if (__builtin_add_overflow(size / alignment, 1, &aligned)) return -1;
            if (__builtin_mul_overflow(aligned, alignment, &aligned)) return -1;
        }

        struct dma_heap_allocation_data allocation_request = {
            .len = aligned,
            .fd_flags = O_RDWR | O_CLOEXEC,
        };
        if (ioctl(dma_heap_fd, DMA_HEAP_IOCTL_ALLOC, &allocation_request) < 0) return -1;
        return allocation_request.fd;
    }

    std::shared_ptr<IMemoryBufferShare> mMemSharing;
    std::shared_ptr<ICommandProcessor> mCmdProcessor;
    const char* kSharedBufferHeap = "/dev/dma_heap/system";
    const char* kSecureBufferHeap = "/dev/dma_heap/pkvm_dma_buf_heap";
    static constexpr size_t kBufferSize = (64 * 1024 * 1024);
};

TEST_F(MemShareTest, Ping) {
    std::vector<MemoryBufferReference> buffRef;
    std::vector<uint8_t> cmdIn;
    std::vector<uint8_t> cmdOut;
    auto status = mCmdProcessor->processCommand("ping", buffRef, cmdIn, &cmdOut);
    EXPECT_TRUE(status.isOk()) << "ping failed: " << status.getMessage();
}

TEST_F(MemShareTest, ShareAndIncrement) {
    int fd = allocate_buffer(kBufferSize, kSharedBufferHeap);
    ASSERT_GE(fd, 0) << "Failed to allocate buffer from " << kSharedBufferHeap;

    uint8_t data[5] = {44, 2, 55, 87, 22};
    void* mapped_area = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ASSERT_NE(mapped_area, MAP_FAILED) << "mmap failed";
    memcpy(mapped_area, data, 5);

    ndk::ScopedFileDescriptor pfd(fd);
    ShareMemoryBufferResult aidl_return;
    auto status = mMemSharing->shareMemoryBuffer(pfd, kBufferSize, HOST_BUFFER, &aidl_return);
    ASSERT_TRUE(status.isOk()) << "shareMemoryBuffer failed: " << status.getMessage();

    MemoryBufferToken mem_token;
    status = aidl_return.context->getPortableToken(&mem_token);
    ASSERT_TRUE(status.isOk()) << "getPortableToken failed: " << status.getMessage();

    MemoryBufferReference ref;
    ref.token = std::move(mem_token);
    ref.startOffset = 0;
    ref.sizeBytes = 4096;

    std::vector<MemoryBufferReference> buffRef;
    buffRef.push_back(std::move(ref));
    std::vector<uint8_t> cmdIn;
    std::vector<uint8_t> cmdOut;

    // Test 'print' command
    status = mCmdProcessor->processCommand("print", buffRef, cmdIn, &cmdOut);
    EXPECT_TRUE(status.isOk()) << "print failed: " << status.getMessage();

    uint8_t* mapped_data = static_cast<uint8_t*>(mapped_area);
    EXPECT_EQ(mapped_data[0], 44);

    // Test 'increment' command
    status = mCmdProcessor->processCommand("increment", buffRef, cmdIn, &cmdOut);
    EXPECT_TRUE(status.isOk()) << "increment failed: " << status.getMessage();
    EXPECT_EQ(mapped_data[0], 45);

    int32_t release_result;
    status = aidl_return.context->releaseMemoryBufferContext(&release_result);
    EXPECT_TRUE(status.isOk()) << "releaseMemoryBufferContext failed: " << status.getMessage();

    munmap(mapped_area, 4096);
}

TEST_F(MemShareTest, ShareSecureBuffer) {
    int secure_fd = allocate_buffer(kBufferSize, kSecureBufferHeap);
    EXPECT_FALSE(secure_fd < 0) << "Secure heap " << kSecureBufferHeap << " not available";

    ndk::ScopedFileDescriptor sec_pfd(secure_fd);
    ShareMemoryBufferResult secure_buffer_context;
    auto status = mMemSharing->shareMemoryBuffer(sec_pfd, kBufferSize, SECURE_DISPLAY_FRAME_BUFFER,
                                                 &secure_buffer_context);
    ASSERT_TRUE(status.isOk()) << "shareMemoryBuffer (secure) failed: " << status.getMessage();

    MemoryBufferToken sec_mem_token;
    status = secure_buffer_context.context->getPortableToken(&sec_mem_token);
    ASSERT_TRUE(status.isOk()) << "getPortableToken (secure) failed: " << status.getMessage();

    MemoryBufferReference sec_ref;
    sec_ref.token = std::move(sec_mem_token);
    sec_ref.startOffset = 0;
    sec_ref.sizeBytes = 4096;

    std::vector<MemoryBufferReference> secBuffRef;
    secBuffRef.push_back(std::move(sec_ref));
    std::vector<uint8_t> cmdIn;
    std::vector<uint8_t> cmdOut;

    status = mCmdProcessor->processCommand("print", secBuffRef, cmdIn, &cmdOut);
    EXPECT_TRUE(status.isOk()) << "print (secure) failed: " << status.getMessage();

    int32_t release_result;
    status = secure_buffer_context.context->releaseMemoryBufferContext(&release_result);
    EXPECT_TRUE(status.isOk()) << "releaseMemoryBufferContext (secure) failed: "
                               << status.getMessage();
}
