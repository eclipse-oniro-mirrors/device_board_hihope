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

#include "rk_decodec_node.h"
#include <limits>
#include <memory>

namespace OHOS::Camera {
constexpr uint32_t MPP_FRAME_ALIGNMENT = 16;
constexpr uint32_t MPP_RGBA_BYTES_PER_PIXEL = 4;
constexpr uint32_t MPP_BUFFER_LIMIT_COUNT = 24;
constexpr uint32_t YUV420_CHROMA_FACTOR = 2;
constexpr uint32_t YUYV_BYTES_PER_PIXEL = 2;

static RgaSURF_FORMAT ConvertMppFormatToRgaFormat(MppFrameFormat format)
{
    switch (format & MPP_FRAME_FMT_MASK) {
        case MPP_FMT_YUV420SP:
            return RK_FORMAT_YCbCr_420_SP; // NV12
        case MPP_FMT_YUV420SP_VU:
            return RK_FORMAT_YCrCb_420_SP; // NV21
        case MPP_FMT_YUV420P:
            return RK_FORMAT_YCbCr_420_P;  // I420
        case MPP_FMT_YUV422SP:
            return RK_FORMAT_YCbCr_422_SP; // NV16
        case MPP_FMT_YUV422SP_VU:
            return RK_FORMAT_YCrCb_422_SP; // NV61
        case MPP_FMT_YUV422P:
            return RK_FORMAT_YCbCr_422_P;
        case MPP_FMT_YUV422_YUYV:
            return RK_FORMAT_YUYV_422;
        case MPP_FMT_YUV422_YVYU:
            return RK_FORMAT_YVYU_422;
        case MPP_FMT_YUV422_UYVY:
            return RK_FORMAT_UYVY_422;
        case MPP_FMT_YUV422_VYUY:
            return RK_FORMAT_VYUY_422;
        case MPP_FMT_YUV400:
            return RK_FORMAT_YCbCr_400;
        case MPP_FMT_YUV420SP_10BIT:
            return RK_FORMAT_YCbCr_420_SP_10B;
        case MPP_FMT_YUV422SP_10BIT:
            return RK_FORMAT_YCbCr_422_SP_10B;
        default:
            CAMERA_LOGE("RKDecodecNode unsupported mpp frame format:%{public}d", format);
            return RK_FORMAT_UNKNOWN;
    }
}

RKDecodecNode::RKDecodecNode(const std::string& name, const std::string& type, const std::string &cameraId)
    : NodeBase(name, type, cameraId)
{
    RetCode rc = RC_OK;
    deviceManager_ = IDeviceManager::GetInstance();
    if (deviceManager_ == nullptr) {
        CAMERA_LOGE("Get device manager failed.");
        return;
    }
    rc = GetDeviceController();
    if (rc == RC_ERROR) {
        CAMERA_LOGE("GetDeviceController failed.");
        return;
    }
}

struct MetadataTag {
    std::string cameraId1 = "lcam001";
    CameraId cameraId2 = CAMERA_FIRST;
};

const MetadataTag OHOS_MAP_CAMERA_ID[] = {
    { "lcam001", CAMERA_THIRD },
    { "lcam002", CAMERA_THIRD },
    { "lcam003", CAMERA_FOURTH },
    { "lcam004", CAMERA_FIFTH },
    { "lcam005", CAMERA_SIXTH },
};

CameraId RKDecodecNode::ConvertCameraId(const std::string &cameraId)
{
    for (auto cameraID : OHOS_MAP_CAMERA_ID) {
        if (cameraID.cameraId1 == cameraId) {
            return cameraID.cameraId2;
        }
    }
    return CAMERA_FIRST;
}

RetCode RKDecodecNode::GetDeviceController()
{
    CameraId cameraId = ConvertCameraId(cameraId_);
    sensorController_ = std::static_pointer_cast<SensorController>
        (deviceManager_->GetController(cameraId, DM_M_SENSOR, DM_C_SENSOR));
    if (sensorController_ == nullptr) {
        CAMERA_LOGE("Get device controller failed");
        return RC_ERROR;
    }
    return RC_OK;
}

RKDecodecNode::~RKDecodecNode()
{
    DecodeImageDeInit();
    CAMERA_LOGI("~RKDecodecNode Node exit.");
}

uint32_t RKDecodecNode::GetInputFormat()
{
    return deviceManager_ ? deviceManager_->GetPreferredFormat(ConvertCameraId(cameraId_)) : 0;
}

RetCode RKDecodecNode::Start(const int32_t streamId)
{
    // A fork still reads the linear buffer when a photo or video request arrives.
    const auto ports = GetOutPorts();
    const auto peer = ports.size() == 1 && ports.front() ? ports.front()->Peer() : nullptr;
    const auto next = peer ? peer->GetNode() : nullptr;
    directPreview_ = next && next->GetName().rfind("RKCodec#", 0) == 0;
    CAMERA_LOGI("RKDecodecNode::Start streamId = %{public}d\n", streamId);
    return RC_OK;
}

RetCode RKDecodecNode::Stop(const int32_t streamId)
{
    CAMERA_LOGI("RKDecodecNode::Stop streamId = %{public}d\n", streamId);
    DecodeImageDeInit();
    return RC_OK;
}

static bool CanWritePreviewSurface(const IBuffer& buffer, const rga_buffer_t& src)
{
    const uint32_t width = buffer.GetWidth();
    const uint32_t height = buffer.GetHeight();
    const int fd = buffer.GetFileDescriptor();
    if (buffer.GetSourceType() != CAMERA_BUFFER_SOURCE_TYPE_EXTERNAL || buffer.GetEncodeType() != CAMERA_ENCODE_NULL ||
        buffer.GetFormat() != CAMERA_FORMAT_YCRCB_420_SP || fd < 0 || src.fd < 0 || fd == src.fd ||
        width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0 || buffer.GetStride() != width ||
        width != src.width || height != src.height ||
        width != buffer.GetCurWidth() || height != buffer.GetCurHeight()) {
        return false;
    }

    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    return pixels + pixels / YUV420_CHROMA_FACTOR <= buffer.GetSuffaceBufferSize();
}

void RKDecodecNode::RgaCopy(MppFrame frame, std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT destfmt)
{
    MppBuffer mppBuf = mpp_frame_get_buffer(frame);
    if (!mppBuf || mpp_frame_get_errinfo(frame) || mpp_frame_get_discard(frame)) {
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        return;
    }
    int srcFd = mpp_buffer_get_fd(mppBuf);
    RK_U32 width = mpp_frame_get_width(frame);
    RK_U32 height = mpp_frame_get_height(frame);
    RK_U32 wstride = mpp_frame_get_hor_stride(frame);
    RK_U32 hstride = mpp_frame_get_ver_stride(frame);
    uint32_t dstWidth = buffer->GetWidth();
    uint32_t dstHeight = buffer->GetHeight();
    uint32_t dstStride = dstWidth;
    MppFrameFormat mppFmt = mpp_frame_get_fmt(frame);
    RgaSURF_FORMAT srcFmt = ConvertMppFormatToRgaFormat(mppFmt);
    if (srcFmt == RK_FORMAT_UNKNOWN) {
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        return;
    }

    CAMERA_LOGD("RKDecodecNode::RgaCopy src[%{public}u x %{public}u stride:%{public}u/%{public}u "
        "mppfmt:%{public}d rgafmt:%{public}d] dst[%{public}u x %{public}u stride:%{public}u "
        "fd:%{public}d fmt:%{public}d] errinfo:%{public}u",
        width, height, wstride, hstride, mppFmt, srcFmt,
        dstWidth, dstHeight, dstStride, buffer->GetFileDescriptor(), destfmt,
        mpp_frame_get_errinfo(frame));

    rga_buffer_t src = wrapbuffer_fd_t(
        srcFd, width, height, wstride, hstride,
        srcFmt);
    if (directPreview_ && mppJpegInited_ && destfmt == RK_FORMAT_YCrCb_420_SP &&
        CanWritePreviewSurface(*buffer, src)) {
        rga_buffer_t surface = wrapbuffer_fd_t(buffer->GetFileDescriptor(), dstWidth, dstHeight,
            dstStride, dstHeight, destfmt);
        // StreamTunnel submits without a fence. Complete the write before handing off the buffer.
        if (imcopy(src, surface, 1) == IM_STATUS_SUCCESS) {
            buffer->SetIsValidDataInSurfaceBuffer(true);
            return;
        }
        CAMERA_LOGW("RGA preview write failed, falling back to linear output");
    }
    rga_buffer_t dst = wrapbuffer_virtualaddr_t(
        buffer->GetVirAddress(), dstWidth, dstHeight,
        dstStride, dstHeight, destfmt);

    IM_STATUS ret = imcopy(src, dst);
    if (ret != IM_STATUS_SUCCESS) {
        CAMERA_LOGE("RgaCopy failed: %s", imStrError_t(ret));
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        return;
    }
}

void RKDecodecNode::JpegDecInit()
{
    if (CreateJpegDecoder() == RC_OK && ConfigJpegDecoder() == RC_OK) {
        CAMERA_LOGI("RKDecodecNode::jpegDecInit init success");
        mppJpegInited_ = true;
        return;
    }
    DecodeImageDeInit();
    CAMERA_LOGE("RKDecodecNode::jpegDecInit init failed ");
    mppJpegInited_ = false;
    return;
}

RetCode RKDecodecNode::CreateJpegDecoder()
{
    MPP_RET ret = mpp_create(&ctx_, &mpi_);
    if (ret || !ctx_ || !mpi_) {
        CAMERA_LOGE("RKDecodecNode::JpegDecInit mpp_create failed with ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpp_init(ctx_, MPP_CTX_DEC, MPP_VIDEO_CodingMJPEG);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::JpegDecInit mpp_init failed with ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpp_buffer_group_get_internal(&frmGrp_, MPP_BUFFER_TYPE_ION);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::JpegDecInit get output buffer group failed with ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpp_frame_init(&frame_);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecInit init ouput frame failed with ret = %{public}d", ret);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::ConfigJpegDecoder()
{
    if (mpp_dec_cfg_init(&cfg_) != MPP_OK || !cfg_) {
        return RC_ERROR;
    }
    MPP_RET ret = mpi_->control(ctx_, MPP_DEC_GET_CFG, cfg_);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecInit get cfg failed with ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpp_dec_cfg_set_u32(cfg_, "base:split_parse", 1);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecInit set split mode = 1 failed with ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpi_->control(ctx_, MPP_DEC_SET_CFG, cfg_);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecInit set split mode cfg failed with ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpp_buffer_group_get_internal(&pckGrp_, MPP_BUFFER_TYPE_ION);
    if (ret || pckGrp_ == NULL) {
        CAMERA_LOGE("RKDecodecNode::jpegDecInit get input buffer group failed with ret = %{public}d", ret);
        return RC_ERROR;
    }
    return RC_OK;
}

void RKDecodecNode::JpegDecodec(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt)
{
    if (!mppJpegInited_) {
        JpegDecInit();
        if (!mppJpegInited_) {
            buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
            return;
        }
    }

    if (PrepareJpegDecodeBuffer(buffer) != RC_OK ||
        mpp_packet_init_with_buffer(&packet_, packetBuf_) != MPP_OK || !packet_) {
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        DecodeImageDeInit();
        return;
    }

    mpp_packet_set_pos(packet_, mpp_buffer_get_ptr(packetBuf_));
    mpp_packet_set_length(packet_, buffer->GetEsFrameInfo().size);
    mpp_packet_set_eos(packet_);
    if (SendJpegDecodePacket(packet_) != RC_OK ||
        OutputJpegDecodeFrame(buffer, fmt) != RC_OK ||
        ReleaseJpegDecodePacket() != RC_OK) {
        // A task may still own the packet. Stop the decoder before releasing its buffers.
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        DecodeImageDeInit();
        return;
    }

    // Reuse the backing buffer only after MPP has returned the input task.
    if (buffer->GetBufferStatus() == CAMERA_BUFFER_STATUS_OK) {
        buffer->SetEsFrameSize(-1);
    }
}

RetCode RKDecodecNode::PrepareJpegDecodeBuffer(std::shared_ptr<IBuffer>& buffer)
{
    RK_U32 horStride = MPP_ALIGN(buffer->GetWidth(), MPP_FRAME_ALIGNMENT);
    RK_U32 verStride = MPP_ALIGN(buffer->GetHeight(), MPP_FRAME_ALIGNMENT);
    EsFrameInfo esInfo = buffer->GetEsFrameInfo();

    if (frmBuf_ == NULL) {
        MPP_RET ret = mpp_buffer_get(frmGrp_, &frmBuf_, horStride * verStride * MPP_RGBA_BYTES_PER_PIXEL);
        if (ret || frmBuf_ == NULL) {
            CAMERA_LOGI("RKDecodecNode::jpegDecInit get output buffer failed with ret = %{public}d", ret);
            frmBuf_ = NULL;
            return RC_ERROR;
        }
        mpp_frame_set_buffer(frame_, frmBuf_);
    }

    if (esInfo.size <= 0 || static_cast<uint32_t>(esInfo.size) > buffer->GetSize()) {
        return RC_ERROR;
    }
    const size_t payload = static_cast<size_t>(esInfo.size);
    if (packetBuf_ && mpp_buffer_get_size(packetBuf_) < payload) {
        mpp_buffer_put(packetBuf_);
        packetBuf_ = nullptr;
    }
    if (!packetBuf_) {
        MPP_RET ret = mpp_buffer_get(pckGrp_, &packetBuf_, payload);
        if (ret || packetBuf_ == NULL) {
            CAMERA_LOGI("RKDecodecNode::jpegDecInit get packet buffer failed with ret = %{public}d", ret);
            packetBuf_ = NULL;
            return RC_ERROR;
        }
    }

    void *data = mpp_buffer_get_ptr(packetBuf_);
    if (data == nullptr) {
        CAMERA_LOGE("RKDecodecNode::jpegDecodec data = nullptr");
        return RC_ERROR;
    }

    errno_t errnum = memcpy_s(data, mpp_buffer_get_size(packetBuf_), buffer->GetVirAddress(), payload);
    if (errnum != EOK) {
        CAMERA_LOGE("memcpy_s failed with errno:%{public}d", errnum);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::SendJpegDecodePacket(MppPacket packet)
{
    MppTask task = NULL;
    MPP_RET ret = mpi_->poll(ctx_, MPP_PORT_INPUT, MPP_POLL_BLOCK);
    if (ret) {
        CAMERA_LOGI("RKDecodecNode::jpegDecodec input poll set block failed ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpi_->dequeue(ctx_, MPP_PORT_INPUT, &task);
    if (ret || task == NULL) {
        CAMERA_LOGI("RKDecodecNode::jpegDecodec dequeue input task failed ret = %{public}d", ret);
        return RC_ERROR;
    }

    if (mpp_task_meta_set_packet(task, KEY_INPUT_PACKET, packet) != MPP_OK ||
        mpp_task_meta_set_frame(task, KEY_OUTPUT_FRAME, frame_) != MPP_OK) {
        CAMERA_LOGE("Failed to configure JPEG input task");
        return RC_ERROR;
    }

    ret = mpi_->enqueue(ctx_, MPP_PORT_INPUT, task);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecodec enqueue input task failed ret = %{public}d", ret);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::OutputJpegDecodeFrame(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt)
{
    MppTask task = NULL;
    MppFrame frameOut = NULL;
    MPP_RET ret = mpi_->poll(ctx_, MPP_PORT_OUTPUT, MPP_POLL_BLOCK);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecodec output poll set block failed ret = %{public}d", ret);
        return RC_ERROR;
    }

    ret = mpi_->dequeue(ctx_, MPP_PORT_OUTPUT, &task);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecodec dequeue output task failed ret = %{public}d", ret);
        return RC_ERROR;
    }

    if (task == nullptr) {
        CAMERA_LOGE("Missing JPEG output task");
        return RC_ERROR;
    }
    if (mpp_task_meta_get_frame(task, KEY_OUTPUT_FRAME, &frameOut) == MPP_OK && frameOut != nullptr) {
        RgaCopy(frameOut, buffer, fmt);
    } else {
        // Return both MPP tasks, but never publish the compressed input as NV21.
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
    }
    ret = mpi_->enqueue(ctx_, MPP_PORT_OUTPUT, task);
    if (ret != MPP_OK) {
        CAMERA_LOGE("RKDecodecNode::jpegDecodec enqueue output task failed ret = %{public}d", ret);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::ReleaseJpegDecodePacket()
{
    MppTask task = NULL;
    MppPacket packetOut = NULL;
    MPP_RET ret = mpi_->dequeue(ctx_, MPP_PORT_INPUT, &task);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::jpegDecodec enqueue input task failed at end ret = %{public}d", ret);
        return RC_ERROR;
    }

    if (task == nullptr) {
        CAMERA_LOGE("Missing JPEG input task");
        return RC_ERROR;
    }
    const bool returned = mpp_task_meta_get_packet(task, KEY_INPUT_PACKET, &packetOut) == MPP_OK &&
        packetOut == packet_;
    if (returned) {
        mpp_packet_deinit(&packet_);
        packet_ = nullptr;
    }
    ret = mpi_->enqueue(ctx_, MPP_PORT_INPUT, task);
    if (!returned || ret != MPP_OK) {
        CAMERA_LOGE("Failed to return JPEG input task, ret = %{public}d", ret);
        return RC_ERROR;
    }
    return RC_OK;
}

void RKDecodecNode::DecodeImageDeInit()
{
    CAMERA_LOGD("RKDecodecNode::DecodeImageDeInit start");
    MPP_RET ret         = MPP_OK;

    if (ctx_ && mpi_ && (mppJpegInited_ || mppDecImageInited_)) {
        ret = mpi_->reset(ctx_);
        if (ret) {
            CAMERA_LOGE("RKDecodecNode::DecodeImageDeInit reset MppCtx failed");
        }
    }

    if (ctx_) {
        mpp_destroy(ctx_);
        ctx_ = NULL;
    }

    mpi_ = nullptr;
    if (packet_) {
        mpp_packet_deinit(&packet_);
        packet_ = NULL;
    }

    if (frame_) {
        mpp_frame_deinit(&frame_);
        frame_ = NULL;
    }

    if (frmBuf_) {
        mpp_buffer_put(frmBuf_);
        frmBuf_ = NULL;
    }

    if (packetBuf_) {
        mpp_buffer_put(packetBuf_);
        packetBuf_ = NULL;
    }

    if (frmGrp_) {
        mpp_buffer_group_put(frmGrp_);
        frmGrp_ = NULL;
    }

    if (pckGrp_) {
        mpp_buffer_group_put(pckGrp_);
        pckGrp_ = NULL;
    }

    if (cfg_) {
        mpp_dec_cfg_deinit(cfg_);
        cfg_ = NULL;
    }
    mppDecImageInited_ = false;
    mppJpegInited_ = false;

    CAMERA_LOGD("RKDecodecNode::DecodeImageDeInit exit");
    return;
}

void RKDecodecNode::DecodeImageInit(MppCodingType type)
{
    CAMERA_LOGD("RKDecodecNode::DecodeImageInit start");
    if (CreateImageDecoder(type) == RC_OK) {
        mppDecImageInited_ = true;
        CAMERA_LOGD("RKDecodecNode::DecodeImageInit exit");
        return;
    }
    DecodeImageDeInit();
    return;
}

RetCode RKDecodecNode::CreateImageDecoder(MppCodingType type)
{
    MPP_RET ret = mpp_packet_init(&packet_, NULL, 0);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::AvcDecodec mpp_packet_init failed\n");
        return RC_ERROR;
    }

    ret = mpp_create(&ctx_, &mpi_);
    if (ret) {
        CAMERA_LOGE("mpp_create failed\n");
        return RC_ERROR;
    }

    ret = mpp_init(ctx_, MPP_CTX_DEC, type);
    if (ret) {
        CAMERA_LOGE("%p mpp_init failed\n", ctx_);
        return RC_ERROR;
    }

    return mpp_dec_cfg_init(&cfg_) == MPP_OK ? RC_OK : RC_ERROR;
}

void RKDecodecNode::DecodeImage(std::shared_ptr<IBuffer>& buffer, MppCodingType type, RgaSURF_FORMAT fmt)
{
    if (type == MPP_VIDEO_CodingMJPEG) {
        JpegDecodec(buffer, fmt);
        return;
    }

    if (EnsureImageDecoder(buffer, type) != RC_OK ||
        SendDecodePacket(buffer) != RC_OK ||
        GetDecodeFrame() != RC_OK) {
        return;
    }

    ProcessDecodeFrame(buffer, fmt);
    return;
}

RetCode RKDecodecNode::EnsureImageDecoder(std::shared_ptr<IBuffer>& buffer, MppCodingType type)
{
    if (mppDecImageInited_) {
        return RC_OK;
    }

    DecodeImageInit(type);
    if (!mppDecImageInited_ || ctx_ == NULL || mpi_ == NULL || packet_ == NULL) {
        CAMERA_LOGE("RKDecodecNode::DecodeImage init decoder failed");
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::SendDecodePacket(std::shared_ptr<IBuffer>& buffer)
{
    if (buffer == nullptr || buffer->GetBufferStatus() == CAMERA_BUFFER_STATUS_INVALID) {
        CAMERA_LOGE("RKDecodecNode::DecodeImage buffer == nullptr");
        return RC_ERROR;
    }

    EsFrameInfo esInfo = buffer->GetEsFrameInfo();
    size_t packetSize = esInfo.size > 0 ? static_cast<size_t>(esInfo.size) : buffer->GetSize();
    if (packetSize == 0 || packetSize > buffer->GetSize()) {
        CAMERA_LOGE("RKDecodecNode::DecodeImage invalid packet size = %{public}zu, buffer size = %{public}u",
            packetSize, buffer->GetSize());
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
        return RC_ERROR;
    }

    mpp_packet_set_data(packet_, buffer->GetVirAddress());
    mpp_packet_set_size(packet_, packetSize);
    mpp_packet_set_pos(packet_, buffer->GetVirAddress());
    mpp_packet_set_length(packet_, packetSize);

    // Send the packet to the decoder
    MPP_RET ret = mpi_->decode_put_packet(ctx_, packet_);
    if (ret != MPP_OK) {
        CAMERA_LOGE("RKDecodecNode::DecodeImage decode_put_packet failed ret %{public}d\n", ret);
        buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_DROP);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::GetDecodeFrame()
{
    // Get a single frame and process it
    MPP_RET ret = mpi_->decode_get_frame(ctx_, &frame_);
    if (MPP_ERR_TIMEOUT == ret) {
        CAMERA_LOGE("RKDecodecNode::%p decode_get_frame failed too much time\n", ctx_);
    } else if (ret) {
        CAMERA_LOGE("RKDecodecNode::%p decode_get_frame failed ret %{public}d\n", ctx_, ret);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::ProcessDecodeFrame(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt)
{
    if (!frame_) {
        return RC_OK;
    }

    if (mpp_frame_get_info_change(frame_)) {
        if (HandleDecodeInfoChange() != RC_OK) {
            return RC_ERROR;
        }
    } else {
        HandleDecodedFrame(buffer, fmt);
    }
    mpp_frame_deinit(&frame_);
    frame_ = NULL;
    return RC_OK;
}

RetCode RKDecodecNode::HandleDecodeInfoChange()
{
    RK_U32 width = mpp_frame_get_width(frame_);
    RK_U32 height = mpp_frame_get_height(frame_);
    RK_U32 horStride = mpp_frame_get_hor_stride(frame_);
    RK_U32 verStride = mpp_frame_get_ver_stride(frame_);
    RK_U32 bufSize = mpp_frame_get_buf_size(frame_);
    CAMERA_LOGI("RKDecodecNode::decode_get_frame get info changed found\n");
    CAMERA_LOGI("RKDecodecNode::decoder require buffer w:h [%d:%d] stride [%d:%d] buf_size %d",
        width, height, horStride, verStride, bufSize);

    if (NULL == frmGrp_) {
        MPP_RET ret = mpp_buffer_group_get_internal(&frmGrp_, MPP_BUFFER_TYPE_DRM);
        if (ret) {
            CAMERA_LOGE("RKDecodecNode::get mpp buffer group failed ret %d\n", ret);
            return RC_ERROR;
        }
        ret = mpi_->control(ctx_, MPP_DEC_SET_EXT_BUF_GROUP, frmGrp_);
        if (ret) {
            CAMERA_LOGE("RKDecodecNode::set buffer group failed ret %d\n", ret);
            return RC_ERROR;
        }
    } else {
        MPP_RET ret = mpp_buffer_group_clear(frmGrp_);
        if (ret) {
            CAMERA_LOGE("RKDecodecNode::clear buffer group failed ret %d\n", ret);
            return RC_ERROR;
        }
    }

    MPP_RET ret = mpp_buffer_group_limit_config(frmGrp_, bufSize, MPP_BUFFER_LIMIT_COUNT);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::limit buffer group failed ret %d\n", ret);
        return RC_ERROR;
    }
    ret = mpi_->control(ctx_, MPP_DEC_SET_DISABLE_ERROR, NULL);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::set disable error failed ret %d\n", ret);
        return RC_ERROR;
    }
    ret = mpi_->control(ctx_, MPP_DEC_SET_INFO_CHANGE_READY, NULL);
    if (ret) {
        CAMERA_LOGE("RKDecodecNode::info change ready failed ret %d\n", ret);
        return RC_ERROR;
    }
    return RC_OK;
}

RetCode RKDecodecNode::HandleDecodedFrame(std::shared_ptr<IBuffer>& buffer, RgaSURF_FORMAT fmt)
{
    RK_U32 errInfo = mpp_frame_get_errinfo(frame_) | mpp_frame_get_discard(frame_);
    if (errInfo) {
        CAMERA_LOGE("RKDecodecNode::decoder_get_frame get err info:%d discard:%d.\n",
            mpp_frame_get_errinfo(frame_), mpp_frame_get_discard(frame_));
        return RC_ERROR;
    }

    RgaCopy(frame_, buffer, fmt);
    if (buffer->GetBufferStatus() == CAMERA_BUFFER_STATUS_OK) {
        buffer->SetEsFrameSize(-1);
    }
    decSuccess_ = true;
    return RC_OK;
}

static RetCode ConvertRawToNv21(const std::shared_ptr<IBuffer>& buffer, bool isYuyv)
{
    const uint32_t width = buffer->GetCurWidth();
    const uint32_t height = buffer->GetCurHeight();
    const uint64_t pixelCount = static_cast<uint64_t>(width) * height;
    const size_t capacity = buffer->GetSize();
    auto* address = buffer->GetVirAddress();
    if (address == nullptr || pixelCount == 0 || pixelCount > capacity ||
        width % YUV420_CHROMA_FACTOR != 0 || height % YUV420_CHROMA_FACTOR != 0) {
        CAMERA_LOGE("RKDecodecNode invalid raw frame dimensions or buffer");
        return RC_ERROR;
    }

    const uint64_t outputSize = pixelCount + pixelCount / YUV420_CHROMA_FACTOR;
    const uint64_t inputSize = isYuyv ? pixelCount * YUYV_BYTES_PER_PIXEL : outputSize;
    const auto bytesUsed = buffer->GetEsFrameInfo().size;
    if (inputSize > capacity || outputSize > static_cast<uint64_t>(std::numeric_limits<int32_t>::max()) ||
        (bytesUsed > 0 && inputSize > static_cast<uint64_t>(bytesUsed))) {
        CAMERA_LOGE("RKDecodecNode incomplete raw frame");
        return RC_ERROR;
    }
    auto output = std::make_unique<uint8_t[]>(static_cast<size_t>(outputSize));

    rga_info_t src = {};
    src.fd = -1;
    src.virAddr = address;
    src.mmuFlag = 1;
    rga_info_t dst = {};
    dst.fd = -1;
    dst.virAddr = output.get();
    dst.mmuFlag = 1;
    rga_set_rect(&src.rect, 0, 0, width, height, width, height, isYuyv ? RK_FORMAT_YUYV_422 : RK_FORMAT_YCbCr_420_SP);
    rga_set_rect(&dst.rect, 0, 0, width, height, width, height, RK_FORMAT_YCrCb_420_SP);
    RockchipRga rga;
    if (rga.RkRgaBlit(&src, &dst, nullptr) != 0 || rga.RkRgaFlush() != 0 ||
        memcpy_s(address, capacity, output.get(), static_cast<size_t>(outputSize)) != EOK) {
        CAMERA_LOGE("RKDecodecNode raw frame conversion to NV21 failed");
        return RC_ERROR;
    }

    buffer->SetCurFormat(CAMERA_FORMAT_YCRCB_420_SP);
    buffer->SetFormat(CAMERA_FORMAT_YCRCB_420_SP);
    buffer->SetIsValidDataInSurfaceBuffer(false);
    buffer->SetEsFrameSize(static_cast<int32_t>(outputSize));
    return RC_OK;
}

void RKDecodecNode::ProcessInputFrame(std::shared_ptr<IBuffer>& buffer, uint32_t preferredFormat)
{
    switch (preferredFormat) {
        case V4L2_PIX_FMT_MJPEG:
            DecodeImage(buffer, MPP_VIDEO_CodingMJPEG, RK_FORMAT_YCrCb_420_SP);
            buffer->SetCurFormat(CAMERA_FORMAT_YCRCB_420_SP);
            break;
        case V4L2_PIX_FMT_H264:
            DecodeImage(buffer, MPP_VIDEO_CodingAVC, RK_FORMAT_YCrCb_420_SP);
            buffer->SetCurFormat(CAMERA_FORMAT_YCRCB_420_SP);
            if (decSuccess_) {
                decSuccess_ = false;
            } else {
                buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_DROP);
            }
            break;
        case V4L2_PIX_FMT_YUYV:
        case V4L2_PIX_FMT_NV12:
            if (ConvertRawToNv21(buffer, preferredFormat == V4L2_PIX_FMT_YUYV) != RC_OK) {
                buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
            }
            break;
        default:
            buffer->SetBufferStatus(CAMERA_BUFFER_STATUS_INVALID);
            break;
    }
}

void RKDecodecNode::DeliverBuffer(std::shared_ptr<IBuffer>& buffer)
{
    if (buffer == nullptr) {
        CAMERA_LOGE("RKDecodecNode::DeliverBuffer frameSpec is null");
        return;
    }

    if (buffer->GetBufferStatus() != CAMERA_BUFFER_STATUS_OK) {
        CAMERA_LOGE("BufferStatus() != CAMERA_BUFFER_STATUS_OK");
        return NodeBase::DeliverBuffer(buffer);
    }

    CAMERA_LOGD("RKDecodecNode::DeliverBuffer encType=%{public}d,format=%{public}d %{public}dx%{public}d, "
        "buffersize = %{public}d",
        buffer->GetEncodeType(), buffer->GetFormat(), buffer->GetWidth(), buffer->GetHeight(), buffer->GetSize());

    if (deviceManager_ == nullptr) {
        CAMERA_LOGE("RKDecodecNode::DeliverBuffer deviceManager_ is null");
        return NodeBase::DeliverBuffer(buffer);
    }
    const uint32_t preferredFormat = GetInputFormat();

    buffer->SetCurWidth(wide_);
    buffer->SetCurHeight(high_);
    ProcessInputFrame(buffer, preferredFormat);

    NodeBase::DeliverBuffer(buffer);
    return;
}

REGISTERNODE(RKDecodecNode, {"RKDecodec"})
} // namespace OHOS::Camera
