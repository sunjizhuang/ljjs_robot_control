#!/bin/bash
# ══════════════════════════════════════════════════════════════
# run.sh — 启动 lljs_ctrl
#
# 用法 (工程根目录或任意目录执行):
#   ./scripts/run.sh                                  # 默认配置搜索路径
#   ./scripts/run.sh config/config.yaml               # 指定配置文件
#   ./scripts/run.sh config/config.yaml /tmp/lljs.log # 同时把日志落盘
#
# 动态库搜索路径 (自动, 两种布局兼容):
#   板端部署布局 (deploy.sh):  ./lib/
#   开发机布局:                ./third_party/{agora_sdk,rockchip_mpp,alsa}/lib/aarch64
# ══════════════════════════════════════════════════════════════
cd "$(dirname "$0")/.."

CONFIG="${1:-}"
LOGFILE="${2:-}"

if [ ! -x "./lljs_ctrl" ]; then
    echo "错误: 可执行文件 ./lljs_ctrl 不存在，请先编译:"
    echo "  ./scripts/build.sh        # arm + Agora (产出 build-arm/lljs_ctrl)"
    echo "  ./scripts/deploy.sh ...   # 或直接部署到板端后在板上运行"
    exit 1
fi

# ── 动态库路径 (存在才加入, 板端 lib/ 优先) ──
LD_ADD=""
for d in lib \
         third_party/agora_sdk/lib/aarch64 \
         third_party/rockchip_mpp/lib/aarch64 \
         third_party/alsa/lib/aarch64 \
         lib/aarch64; do
    [ -d "$d" ] && LD_ADD="$LD_ADD$(pwd)/$d:"
done
export LD_LIBRARY_PATH="${LD_ADD}${LD_LIBRARY_PATH}"

# ── 校验配置 (显式指定时) ──
if [ -n "$CONFIG" ]; then
    if ! ./lljs_ctrl --check-config -c "$CONFIG"; then
        echo "配置校验失败，退出"
        exit 1
    fi
fi

# ── 启动 ──
if [ -n "$LOGFILE" ]; then
    set -o pipefail
    echo "日志落盘: $LOGFILE (终端同步显示)"
    ./lljs_ctrl ${CONFIG:+-c "$CONFIG"} 2>&1 | tee "$LOGFILE"
else
    exec ./lljs_ctrl ${CONFIG:+-c "$CONFIG"}
fi
