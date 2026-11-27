#ifndef AGORA_MPP_MJPEG_DECODER_H
#define AGORA_MPP_MJPEG_DECODER_H

#include <string>
#include <vector>
#include <cstdint>
#include <cstddef>

/*
 * RK3588 Rockchip MPP 硬件 MJPEG 解码器
 *
 * 输入:  单帧 MJPEG (JPEG) 比特流 (来自 V4L2 UVC 采集)
 * 输出:  打包 NV12 裸帧 (stride=width, 无对齐填充), 可直接送 MppEncoder
 *
 * 说明:
 *   - RK 平台 JPEG 解码器对 4:2:0/4:2:2/灰度 JPEG 统一输出 NV12 (420SP)。
 *   - 解码接口为同步语义: put_packet 后轮询 get_frame (内部短暂重试),
 *     仅可在采集线程串行调用 (与 V4l2Capture 帧回调同线程)。
 *   - MPP 句柄用 void* 存放, 头文件不暴露 MPP 类型 (隔离 SDK 依赖)。
 */
class MppMjpegDecoder {
public:
    MppMjpegDecoder() = default;
    ~MppMjpegDecoder() { close(); }

    MppMjpegDecoder(const MppMjpegDecoder&) = delete;
    MppMjpegDecoder& operator=(const MppMjpegDecoder&) = delete;

    /* width/height: 输出 NV12 尺寸; buf_capacity: 输入 JPEG 缓冲上限
     * (传 V4l2Capture::frameSize(), 保证能容纳最大一帧) */
    bool open(int width, int height, size_t buf_capacity, std::string& err);
    void close();
    bool isOpen() const { return opened_; }

    /* 解码一帧 (阻塞, 采集线程调用)。成功时 nv12_out 为打包 NV12 (w*h*1.5)。 */
    bool decode(const uint8_t* jpeg, size_t len, std::vector<uint8_t>& nv12_out);

    size_t frameSize() const { return frame_size_; }

private:
    int      width_       = 0;
    int      height_      = 0;
    size_t   frame_size_  = 0;    /* 输出 NV12 大小 w*h*1.5 */
    size_t   buf_capacity_ = 0;   /* 输入 JPEG 缓冲上限 */
    bool     opened_      = false;
    bool     fmt_warned_  = false; /* 输出格式异常只告警一次 */

    /* MPP 句柄用 void* 存放 (隔离 SDK 依赖) */
    void* ctx_     = nullptr;   /* MppCtx */
    void* mpi_     = nullptr;   /* MppApi* */
    void* pkt_     = nullptr;   /* MppPacket, 复用同一 packet */
    uint8_t* pkt_buf_ = nullptr; /* packet 外部缓冲 (容量 buf_capacity_) */
};

#endif /* AGORA_MPP_MJPEG_DECODER_H */
