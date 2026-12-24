/*
 * Copyright (c) 2026 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *     http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef HOS_CAMERA_RKDECODEC_NODE_H
#define HOS_CAMERA_RKDECODEC_NODE_H

#include "v4l2_device_manager.h"
#include "device_manager_adapter.h"
#include "utils.h"
#include "camera.h"
#include "source_node.h"
#include "sensor_controller.h"
#include "sensor_manager.h"
#include "RockchipRga.h"
#include "RgaUtils.h"
#include "RgaApi.h"
#include "rk_mpi.h"
#include "im2d.h"
#include "mpp_env.h"
#include "mpp_mem.h"
#include "mpp_log.h"
#include "mpp_common.h"
#include "mpp_packet.h"
#include <atomic>

namespace OHOS::Camera {
class RKDecodecNode : public NodeBase {
public:
    RKDecodecNode(const std::string& name, const std::string& type, const std::string &cameraId);
    ~RKDecodecNode() override;
    RetCode Start(const int32_t streamId) override;
    RetCode Stop(const int32_t streamId) override;
    void DeliverBuffer(std::shared_ptr<IBuffer>& buffer) override;
    uint32_t GetInputFormat();

private:
    CameraId ConvertCameraId(const std::string &cameraId);
    RetCode GetDeviceController();
    void JpegDecInit();
    RetCode CreateJpegDecoder();
    RetCode ConfigJpegDecoder();
    void JpegDecodec(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt);
    RetCode PrepareJpegDecodeBuffer(std::shared_ptr<IBuffer>& buffer);
    RetCode SendJpegDecodePacket(MppPacket packet);
    RetCode OutputJpegDecodeFrame(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt);
    RetCode ReleaseJpegDecodePacket();
    void DecodeImageInit(MppCodingType type);
    RetCode CreateImageDecoder(MppCodingType type);
    void DecodeImageDeInit();
    void DecodeImage(std::shared_ptr<IBuffer>& buffer, MppCodingType type, RgaSURF_FORMAT fmt);
    void ProcessInputFrame(std::shared_ptr<IBuffer>& buffer, uint32_t preferredFormat);
    RetCode EnsureImageDecoder(std::shared_ptr<IBuffer>& buffer, MppCodingType type);
    RetCode SendDecodePacket(std::shared_ptr<IBuffer>& buffer);
    RetCode GetDecodeFrame();
    RetCode ProcessDecodeFrame(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt);
    RetCode HandleDecodeInfoChange();
    RetCode HandleDecodedFrame(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt);
    void RgaCopy(MppFrame frame, std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt);

    std::shared_ptr<SensorController> sensorController_ = nullptr;
    std::shared_ptr<IDeviceManager> deviceManager_ = nullptr;

    void* halCtx_ = nullptr;
    bool directPreview_ = false;
    bool mppJpegInited_         = false;
    bool mppDecImageInited_     = false;
    MppCtx ctx_                 = NULL;
    MppApi *mpi_                = NULL;
    MppPacket packet_           = NULL;
    MppFrame frame_             = NULL;
    MppBufferGroup frmGrp_      = NULL;
    MppBufferGroup pckGrp_      = NULL;
    MppBuffer frmBuf_           = NULL;
    MppBuffer packetBuf_        = NULL;
    MppDecCfg cfg_              = NULL;

    std::atomic<bool> decSuccess_ = false;
};
} // namespace OHOS::Camera
#endif
