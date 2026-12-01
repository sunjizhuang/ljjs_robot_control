#include "mpp_mjpeg_decoder.h"
#include "../util/log.h"

#include <rockchip/rk_mpi.h>
#include <rockchip/rk_type.h>      /* MPP_VIDEO_CodingMJPEG */
#include <rockchip/mpp_frame.h>    /* MppFrame / MPP_FMT_YUV420SP */
#include <rockchip/mpp_packet.h>
#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_meta.h>     /* KEY_OUTPUT_FRAME (MJPEG external buffer 模式) */
#include <rockchip/rk_mpi_cmd.h>   /* MPP_DEC_SET_OUTPUT_FORMAT / INFO_CHANGE_READY */

#include <cstdlib>
#include <cstring>
#include <unistd.h>

#define TAG "mpp-jdec"

/* get_frame 轮询: JPEG 单帧硬解通常 <2ms; 上限设 15ms 而非 100ms,
 * 避免异常帧长时间占住采集线程 (采集仅 4 个 mmap buffer, 阻塞会连带丢帧) */
static const int kGetFrameRetryMax = 15;
static const useconds_t kGetFrameRetryUs = 1000;

/* 对齐宏 (避免依赖 mpp_common.h): MPP 官方对 MJPEG 输出 buffer 按 16 对齐 */
static inline int align16(int v) { return (v + 15) & ~15; }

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

    /* 2. 初始化 MJPEG 解码器
     * 不设置 PARSER_FAST_MODE / IMMEDIATE_OUT: 这两项面向 H.264 等有重排序的
     * 编码, MJPEG 每帧独立且无重排序; 开启后 parser 会对完整 JPEG 帧误判边界,
     * 表现为 decode_get_frame 持续超时。与官方 mpi_dec_test 默认用法一致。 */
    ret = mpp_init(ctx, MPP_CTX_DEC, MPP_VIDEO_CodingMJPEG);
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_init(DEC/MJPEG) 失败: " + std::to_string(ret);
        mpp_destroy(ctx);
        return false;
    }

    /* 2a. 解码器运行配置: 官方 mpi_dec_test 在 dec_decode 中对所有解码器
     * (含 MJPEG) 执行 GET_CFG → set "base:split_parse"=1 → SET_CFG (声明于
     * rk_vdec_cfg.h, 经 rk_mpi_cmd.h 引入)。本场景每 packet 即一帧,
     * split_parse 非必需, 但为与板上验证成功的 mpi_dec_test 路径完全一致
     * 而保留; 任一步失败仅告警不阻断启动 (兼容老 SDK)。 */
    {
        MppDecCfg cfg = nullptr;
        if (mpp_dec_cfg_init(&cfg) == MPP_OK) {
            if (mpi->control(ctx, MPP_DEC_GET_CFG, cfg) != MPP_OK) {
                LOG_WARN("[%s] MPP_DEC_GET_CFG 失败, 跳过 split_parse 配置", TAG);
            } else if (mpp_dec_cfg_set_u32(cfg, "base:split_parse", 1) != MPP_OK) {
                LOG_WARN("[%s] set base:split_parse 失败, 跳过", TAG);
            } else if (mpi->control(ctx, MPP_DEC_SET_CFG, cfg) != MPP_OK) {
                LOG_WARN("[%s] MPP_DEC_SET_CFG 失败, split_parse 未生效", TAG);
            }
            mpp_dec_cfg_deinit(cfg);
        } else {
            LOG_WARN("[%s] mpp_dec_cfg_init 失败, 跳过 split_parse 配置", TAG);
        }
    }

    /* 2b. 显式指定输出像素格式为 NV12(420SP), 参数类型对齐官方 (thread_decode
     * 传 &MppFrameFormat)。官方仅在 format 为 YUV/RGB 时设置 (mpi_dec_test
     * 默认 MPP_FMT_BUTT 不设置); 本相机实测 420 采样 (yuvj420p), 输出 420SP
     * 合法, 显式设置可防止解码器回退到 422 等格式。 */
    MppFrameFormat out_fmt = MPP_FMT_YUV420SP;
    int fmt_ret = mpi->control(ctx, MPP_DEC_SET_OUTPUT_FORMAT, &out_fmt);
    if (fmt_ret != MPP_OK) {
        LOG_WARN("[%s] MPP_DEC_SET_OUTPUT_FORMAT 失败(%d), 输出格式以解码器为准", TAG, fmt_ret);
    }

    /* 2c. MJPEG 必须走 external buffer 模式 (官方 mpi_dec_test 对 MJPEG 固定
     * 使用 dec_advanced): 解码结果写入通过 KEY_OUTPUT_FRAME 预绑定的输出帧。
     * 若使用内部 buffer 模式, 解码器永远等待输出 buffer, 表现为
     * decode_get_frame 持续超时。buffer 按 4 倍 stride 面积分配 (官方做法,
     * 兼容 422 输出)。 */
    MppBufferGroup grp = nullptr;
    /* 分配器优先级依据 mpp_buffer.h 官方注释: kernel > 5.10 时
     * DMA_HEAP > DRM > ION, 本板 kernel 6.1, 故 DMA_HEAP 优先, 失败回退 DRM */
    ret = mpp_buffer_group_get(&grp, MPP_BUFFER_TYPE_DMA_HEAP,
                               MPP_BUFFER_INTERNAL, TAG, __FUNCTION__);
    if (ret != MPP_OK) {
        ret = mpp_buffer_group_get(&grp, MPP_BUFFER_TYPE_DRM,
                                   MPP_BUFFER_INTERNAL, TAG, __FUNCTION__);
    }
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_buffer_group_get 失败: " + std::to_string(ret);
        mpp_destroy(ctx);
        return false;
    }

    MppBuffer out_buf = nullptr;
    const int hor_stride = align16(width_);
    const int ver_stride = align16(height_);
    ret = mpp_buffer_get(grp, &out_buf, (size_t)hor_stride * ver_stride * 4);
    if (ret != MPP_OK) {
        err = "MJPEG: 输出 buffer 分配失败 (" + std::to_string(hor_stride) + "x"
              + std::to_string(ver_stride) + "x4): " + std::to_string(ret);
        mpp_buffer_group_put(grp);
        mpp_destroy(ctx);
        return false;
    }

    MppFrame out_frame = nullptr;
    ret = mpp_frame_init(&out_frame);
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_frame_init 失败: " + std::to_string(ret);
        mpp_buffer_put(out_buf);
        mpp_buffer_group_put(grp);
        mpp_destroy(ctx);
        return false;
    }
    mpp_frame_set_buffer(out_frame, out_buf);

    /* 3. 输入 packet: 必须 buffer-based (官方 mpi_dec_test dec_advanced 用
     * mpp_packet_init_with_buffer(pkt, slot->buf)), 使 packet 携带带 iova 的
     * DMA buffer。jpegd 硬件解码需要该 buffer; 裸 mpp_packet_init(malloc,size)
     * 的 packet 无 iova, parser 会判为 parse_err → 输出 errinfo=0x1 的空帧
     * (尺寸/stride 全 0), 这正是板上现象。逐帧把采集数据 memcpy 进该 DMA
     * buffer 后复用同一 packet。 */
    MppBuffer in_buf = nullptr;
    ret = mpp_buffer_get(grp, &in_buf, buf_capacity_);
    if (ret != MPP_OK) {
        err = "MJPEG: 输入 DMA buffer 分配失败 (" + std::to_string(buf_capacity_) + " 字节): " + std::to_string(ret);
        mpp_frame_deinit(&out_frame);
        mpp_buffer_put(out_buf);
        mpp_buffer_group_put(grp);
        mpp_destroy(ctx);
        return false;
    }
    ret = mpp_packet_init_with_buffer((MppPacket*)&pkt_, in_buf);
    if (ret != MPP_OK) {
        err = "MJPEG: mpp_packet_init_with_buffer 失败: " + std::to_string(ret);
        mpp_buffer_put(in_buf);
        mpp_frame_deinit(&out_frame);
        mpp_buffer_put(out_buf);
        mpp_buffer_group_put(grp);
        mpp_destroy(ctx);
        return false;
    }
    /* 引用计数: mpp_buffer_get 得 ref=1, init_with_buffer 内部 inc_ref → ref=2。
     * close 时 mpp_packet_deinit 会 put 一次 (→1), 本类再 mpp_buffer_put
     * in_buffer_ 一次 (→0) 归还给 group。 */
    in_buffer_ = in_buf;

    /* 输出 NV12 缓冲一次性预分配, 后续每帧复用 (消除逐帧 resize) */
    out_buf_.resize(frame_size_);

    ctx_        = ctx;
    mpi_        = mpi;
    out_frame_  = out_frame;
    out_buffer_ = out_buf;
    out_grp_    = grp;
    opened_ = true;
    fmt_warned_ = false;
    frame_warned_ = false;
    io_warned_ = false;

    LOG_INFO("[%s] MJPEG 硬解开: %dx%d → NV12 external-buffer 模式 (输入上限 %zu 字节)",
             TAG, width_, height_, buf_capacity_);
    return true;
}

bool MppMjpegDecoder::decode(const uint8_t* jpeg, size_t len)
{
    if (!opened_ || !jpeg || len == 0 || len > buf_capacity_) return false;

    MppCtx  ctx = (MppCtx)ctx_;
    MppApi* mpi = (MppApi*)mpi_;
    MppPacket pkt = (MppPacket)pkt_;

    /* 预绑定帧 (KEY_OUTPUT_FRAME) 由本类持有复用, 任何路径都不可 deinit;
     * 解码器返回的其他帧 (info change/eos/内部帧) 需在此线程归还 */
    auto releaseFrame = [this](MppFrame& f) {
        if (f && (void*)f != out_frame_) {
            mpp_frame_deinit(&f);
        }
        f = nullptr;
    };

    /* 1. 拷贝 JPEG 到 DMA buffer 并更新 packet 描述。
     * packet 由 mpp_packet_init_with_buffer 绑定 in_buffer_, data 即该 buffer
     * 的虚拟地址。每帧把采集数据拷入后重置 pos 到起点、length 设为本帧实际
     * 长度。注意 set_pos 会按官方 mpp_packet.c 逻辑改写 length, 故必须在其后
     * 再 set_length(len), 顺序不可颠倒。 */
    uint8_t* in_ptr = (uint8_t*)mpp_buffer_get_ptr((MppBuffer)in_buffer_);
    if (!in_ptr) {
        LOG_ERR("[%s] 输入 DMA buffer 指针为空 (跳帧)", TAG);
        return false;
    }
    memcpy(in_ptr, jpeg, len);
    mpp_packet_set_pos(pkt, in_ptr);
    mpp_packet_set_length(pkt, len);

    /* 首帧输入字节诊断: 确认 SOI(FFD8)/EOI(FFD9) 与官方工具送入的码流一致 */
    if (!io_warned_) {
        LOG_INFO("[%s] 首帧输入诊断: len=%zu SOI=%02X%02X EOI=%02X%02X",
                 TAG, len, in_ptr[0], in_ptr[1], in_ptr[len-2], in_ptr[len-1]);
        io_warned_ = true;
    }

    /* 2. 通过 packet meta 预绑定输出帧 (MJPEG external buffer 模式, 必须),
     * 然后送入解码器 */
    MppMeta meta = mpp_packet_get_meta(pkt);
    if (meta) {
        mpp_meta_set_frame(meta, KEY_OUTPUT_FRAME, (MppFrame)out_frame_);
    } else if (!frame_warned_) {
        LOG_ERR("[%s] packet 无 meta, 无法绑定 KEY_OUTPUT_FRAME (仅首帧记录)", TAG);
        frame_warned_ = true;
    }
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
            /* info change 帧: 首帧解码器上报分辨率/stride, 此帧无图像数据。
             * external buffer 模式下通常不出现, 但出现时必须确认 READY,
             * 否则解码器停在此状态, 后续帧永远取不到。 */
            if (mpp_frame_get_info_change(frame)) {
                mpi->control(ctx, MPP_DEC_SET_INFO_CHANGE_READY, nullptr);
                releaseFrame(frame);
                usleep(kGetFrameRetryUs);
                continue;
            }
            if (mpp_frame_get_eos(frame)) {
                releaseFrame(frame);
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

    /* 4. errinfo/discard 检查
     * 官方 dec_advanced (MJPEG 的参考路径) 不检查 errinfo/discard, 直接使用帧;
     * dec_simple 中也仅计数并记录, 不视为致命。因此这里不丢弃帧:
     * 记录一次完整诊断信息 (错误码/帧尺寸/格式/输入长度) 后照常拷贝输出。
     * 若画面正常 → errinfo 为良性标记; 若画面异常 → 该日志的错误码即为
     * 下一步定位依据。 */
    RK_U32 errinfo = mpp_frame_get_errinfo(frame);
    RK_U32 discard = mpp_frame_get_discard(frame);
    if (errinfo || discard) {
        if (!frame_warned_) {
            LOG_ERR("[%s] 解码帧被标记 errinfo=0x%x discard=0x%x (帧 %dx%d stride %dx%d fmt=%d, 输入 %zu 字节; 仅首帧记录)",
                    TAG, errinfo, discard,
                    mpp_frame_get_width(frame), mpp_frame_get_height(frame),
                    mpp_frame_get_hor_stride(frame), mpp_frame_get_ver_stride(frame),
                    (int)mpp_frame_get_fmt(frame), len);
            frame_warned_ = true;
        }
        /* 继续执行 (与官方 dec_advanced 行为一致), 由下方 fmt/尺寸检查把关 */
    }

    MppFrameFormat fmt = mpp_frame_get_fmt(frame);
    if (fmt != MPP_FMT_YUV420SP) {
        if (!fmt_warned_) {
            LOG_ERR("[%s] 解码输出格式非 NV12 (fmt=%d), 本版本仅支持 420SP, 丢弃该流", TAG, (int)fmt);
            fmt_warned_ = true;
        }
        releaseFrame(frame);
        return false;
    }

    MppBuffer buf = mpp_frame_get_buffer(frame);
    if (!buf) {
        if (!frame_warned_) {
            LOG_ERR("[%s] 解码帧无 buffer (仅首帧记录)", TAG);
            frame_warned_ = true;
        }
        releaseFrame(frame);
        return false;
    }

    /* 5. 带 stride 拷贝 → 打包 NV12 (y: w 行, uv: w*h/2 行) */
    const uint8_t* src = (const uint8_t*)mpp_buffer_get_ptr(buf);
    if (!src) {
        if (!frame_warned_) {
            LOG_ERR("[%s] 解码 buffer 指针为空 (仅首帧记录)", TAG);
            frame_warned_ = true;
        }
        releaseFrame(frame);
        return false;
    }
    const int  w  = mpp_frame_get_width(frame);
    const int  h  = mpp_frame_get_height(frame);
    const int  hs = mpp_frame_get_hor_stride(frame);
    const int  vs = mpp_frame_get_ver_stride(frame);
    if (w != width_ || h != height_ || hs <= 0 || vs <= 0) {
        if (!frame_warned_) {
            LOG_ERR("[%s] 解码帧尺寸异常: %dx%d stride=%dx%d (期望 %dx%d, 仅首帧记录)",
                    TAG, w, h, hs, vs, width_, height_);
            frame_warned_ = true;
        }
        releaseFrame(frame);
        return false;
    }

    uint8_t* dst = out_buf_.data();

    /* 拷贝策略: stride==width 时平面连续, 整块 memcpy (2 次) 替代逐行 (1.5*h 次);
     * 若 MPP 输出带对齐 padding (hs>w), 仍逐行剥离 padding。 */
    const size_t plane_y = (size_t)w * h;
    const size_t plane_uv = plane_y / 2;
    if (hs == w) {
        /* Y 平面: src[0 .. w*h) 连续 */
        memcpy(dst, src, plane_y);
        /* UV 平面起点按 vs 计算 (即便 hs==w, vs 可能不同) */
        const uint8_t* uv_src = src + (size_t)hs * vs;
        memcpy(dst + plane_y, uv_src, plane_uv);
    } else {
        const uint8_t* y_src = src;
        uint8_t* y_dst = dst;
        for (int row = 0; row < h; ++row) {
            memcpy(y_dst + (size_t)row * w, y_src + (size_t)row * hs, (size_t)w);
        }
        const uint8_t* uv_src = src + (size_t)hs * vs;
        uint8_t* uv_dst = dst + plane_y;
        for (int row = 0; row < h / 2; ++row) {
            memcpy(uv_dst + (size_t)row * w, uv_src + (size_t)row * hs, (size_t)w);
        }
    }

    /* 预绑定帧由本类持有复用 (releaseFrame 已处理该分支), 正常帧无需额外归还 */
    releaseFrame(frame);
    return true;
}

void MppMjpegDecoder::close()
{
    if (!opened_ && !ctx_) return;

    /* 释放顺序精确对齐官方 mpi_dec_test (MPP_TEST_OUT 路径):
     * reset → packet_deinit → frame_deinit → mpp_destroy → buffer_put → 组释放 */
    if (ctx_ && mpi_) {
        ((MppApi*)mpi_)->reset((MppCtx)ctx_);
    }
    if (pkt_) {
        mpp_packet_deinit((MppPacket*)&pkt_);   /* 内部 put in_buffer 一次引用 */
        pkt_ = nullptr;
    }
    if (in_buffer_) {
        mpp_buffer_put((MppBuffer)in_buffer_);  /* 归还本类持有的另一次引用 */
        in_buffer_ = nullptr;
    }
    if (out_frame_) {
        mpp_frame_deinit((MppFrame*)&out_frame_);
        out_frame_ = nullptr;
    }
    if (ctx_ && mpi_) {
        mpp_destroy((MppCtx)ctx_);
    }
    ctx_ = nullptr;
    mpi_ = nullptr;
    if (out_buffer_) {
        mpp_buffer_put((MppBuffer)out_buffer_);
        out_buffer_ = nullptr;
    }
    if (out_grp_) {
        mpp_buffer_group_put((MppBufferGroup)out_grp_);
        out_grp_ = nullptr;
    }
    out_buf_.clear();
    out_buf_.shrink_to_fit();
    opened_ = false;
    LOG_INFO("[%s] MJPEG 硬解已关闭", TAG);
}
