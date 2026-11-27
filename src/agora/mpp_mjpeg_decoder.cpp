#include "mpp_mjpeg_decoder.h"
#include "../util/log.h"

#include <rockchip/rk_mpi.h>
#include <rockchip/rk_type.h>      /* MPP_VIDEO_CodingMJPEG */
#include <rockchip/mpp_frame.h>    /* MppFrame / MPP_FMT_YUV420SP */
#include <rockchip/mpp_packet.h>
#include <rockchip/mpp_buffer.h>
#include <rockchip/rk_mpi_cmd.h>   /* MPP_DEC_SET_PARSER_FAST_MODE / IMMEDIATE_OUT */

#include <cstdlib>
#include <cstring>
#include <unistd.h>

#define TAG "mpp-jdec"

/* get_frame 轮询: JPEG 单帧解码通常 <1ms, 预留 100ms 余量 */
static const int kGetFrameRetryMax = 50;
static const useconds_t kGetFrameRetryUs = 2000;

bool MppMjpegDecoder::open(int width, int height, size_t buf_capacity, std::string& err)
{
    if (opened_) {
        err = "MJPEG 解码器已打开";
        return false;
    }
    if (width <= 0 || height <= 0 || buf_capacity == 0) {
        err = "MJPEG 解码器参数非法";
        return false;
    }
    width_        = width;
    height_       = height;
    buf_capacity_ = buf_capacity;
    frame_size_   = (size_t)width * height * 3 / 2;

    MppCtx  ctx = nullptr;
    MppApi* mpi = nullptr;
    int ret;

    /* 1. 创建解码上下文 */
    ret = mpp_create(&ctx, &mpi);
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_create 失败: " + std::to_string(ret);
        return false;
    }

    /* 2. JPEG 无重排序, 开 parser 快速模式 (需在 init 前设置, 失败不致命) */
    mpi->control(ctx, MPP_DEC_SET_PARSER_FAST_MODE, nullptr);

    ret = mpp_init(ctx, MPP_CTX_DEC, MPP_VIDEO_CodingMJPEG);
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_init(DEC/MJPEG) 失败: " + std::to_string(ret);
        mpp_destroy(ctx);
        return false;
    }

    /* 3. 立即输出 (不等重排), 降低延迟; 老版本不支持时忽略 */
    mpi->control(ctx, MPP_DEC_SET_IMMEDIATE_OUT, nullptr);

    /* 4. packet: 绑定自管理稳定缓冲, 逐帧 memcpy 后复用 */
    pkt_buf_ = (uint8_t*)malloc(buf_capacity_);
    if (!pkt_buf_) {
        err = "MJPEG: packet 缓冲分配失败 (" + std::to_string(buf_capacity_) + " 字节)";
        mpp_destroy(ctx);
        return false;
    }
    ret = mpp_packet_init((MppPacket*)&pkt_, pkt_buf_, buf_capacity_);
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_packet_init 失败: " + std::to_string(ret);
        free(pkt_buf_);
        pkt_buf_ = nullptr;
        mpp_destroy(ctx);
        return false;
    }

    ctx_  = ctx;
    mpi_  = mpi;
    opened_ = true;
    fmt_warned_ = false;

    LOG_INFO("[%s] MJPEG 硬解开: %dx%d → NV12 (输入缓冲上限 %zu 字节)",
             TAG, width_, height_, buf_capacity_);
    return true;
}

bool MppMjpegDecoder::decode(const uint8_t* jpeg, size_t len, std::vector<uint8_t>& nv12_out)
{
    if (!opened_ || !jpeg || len == 0 || len > buf_capacity_) return false;

    MppCtx  ctx = (MppCtx)ctx_;
    MppApi* mpi = (MppApi*)mpi_;
    MppPacket pkt = (MppPacket)pkt_;

    /* 1. 拷贝 JPEG 到稳定缓冲并更新 packet 描述 */
    memcpy(pkt_buf_, jpeg, len);
    mpp_packet_set_pos(pkt, pkt_buf_);
    mpp_packet_set_size(pkt, buf_capacity_);
    mpp_packet_set_length(pkt, len);

    /* 2. 送入解码器 */
    int ret = mpi->decode_put_packet(ctx, pkt);
    if (ret != MPP_OK) {
        LOG_WARN("[%s] decode_put_packet 失败: %d (跳帧)", TAG, ret);
        return false;
    }

    /* 3. 轮询取帧 */
    MppFrame frame = nullptr;
    for (int i = 0; i < kGetFrameRetryMax; ++i) {
        frame = nullptr;
        ret = mpi->decode_get_frame(ctx, &frame);
        if (ret == MPP_OK && frame) {
            if (mpp_frame_get_eos(frame)) {
                mpp_frame_deinit(&frame);
                frame = nullptr;
                continue;
            }
            break;
        }
        usleep(kGetFrameRetryUs);
    }
    if (!frame) {
        LOG_WARN("[%s] decode_get_frame 超时 (跳帧)", TAG);
        return false;
    }

    /* 4. 帧有效性检查 */
    if (mpp_frame_get_errinfo(frame) || mpp_frame_get_discard(frame)) {
        mpp_frame_deinit(&frame);
        return false;
    }

    MppFrameFormat fmt = mpp_frame_get_fmt(frame);
    if (fmt != MPP_FMT_YUV420SP) {
        if (!fmt_warned_) {
            LOG_ERR("[%s] 解码输出格式非 NV12 (fmt=%d), 本版本仅支持 420SP, 丢弃该流", TAG, (int)fmt);
            fmt_warned_ = true;
        }
        mpp_frame_deinit(&frame);
        return false;
    }

    MppBuffer buf = mpp_frame_get_buffer(frame);
    if (!buf) {
        mpp_frame_deinit(&frame);
        return false;
    }

    /* 5. 带 stride 拷贝 → 打包 NV12 (y: w 行, uv: w*h/2 行) */
    const uint8_t* src = (const uint8_t*)mpp_buffer_get_ptr(buf);
    if (!src) {
        mpp_frame_deinit(&frame);
        return false;
    }
    const int  w  = mpp_frame_get_width(frame);
    const int  h  = mpp_frame_get_height(frame);
    const int  hs = mpp_frame_get_hor_stride(frame);
    const int  vs = mpp_frame_get_ver_stride(frame);
    if (w != width_ || h != height_ || hs <= 0 || vs <= 0) {
        mpp_frame_deinit(&frame);
        return false;
    }

    nv12_out.resize(frame_size_);
    uint8_t* dst = nv12_out.data();

    const uint8_t* y_src = src;
    uint8_t* y_dst = dst;
    for (int row = 0; row < h; ++row) {
        memcpy(y_dst + (size_t)row * w, y_src + (size_t)row * hs, (size_t)w);
    }

    const uint8_t* uv_src = src + (size_t)hs * vs;
    uint8_t* uv_dst = dst + (size_t)w * h;
    for (int row = 0; row < h / 2; ++row) {
        memcpy(uv_dst + (size_t)row * w, uv_src + (size_t)row * hs, (size_t)w);
    }

    mpp_frame_deinit(&frame);   /* 归还内部缓冲 */
    return true;
}

void MppMjpegDecoder::close()
{
    if (!opened_ && !ctx_) return;

    if (ctx_ && mpi_) {
        ((MppApi*)mpi_)->reset((MppCtx)ctx_);
        mpp_destroy((MppCtx)ctx_);
    }
    ctx_ = nullptr;
    mpi_ = nullptr;

    if (pkt_) {
        mpp_packet_deinit((MppPacket*)&pkt_);
        pkt_ = nullptr;
    }
    if (pkt_buf_) {
        free(pkt_buf_);
        pkt_buf_ = nullptr;
    }
    opened_ = false;
    LOG_INFO("[%s] MJPEG 硬解已关闭", TAG);
}
