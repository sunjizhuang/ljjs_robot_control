#!/bin/bash
# ══════════════════════════════════════════════════════════════
# build.sh — 编译 lljs_ctrl (CMake)
#
# 用法 (在 Linux 构建机、工程任意目录执行):
#   ./scripts/build.sh        # 默认: arm 交叉编译 + Agora 集成
#                             #   产物: build-arm/lljs_ctrl  (配合 deploy.sh 部署)
#   ./scripts/build.sh arm    # 同默认
#   ./scripts/build.sh x86    # 本机 x86 编译 (不含 Agora, 用于配置/指令逻辑测试)
#                             #   产物: build/lljs_ctrl
#
# 前置 (arm+Agora 首次):
#   ./scripts/prepare_agora_env.sh <板端IP> [root]
#   # 从板端拷贝 SDK/ALSA/MPP 头文件与库到 third_party/
# ══════════════════════════════════════════════════════════════
set -e
cd "$(dirname "$0")/.."

PLATFORM=${1:-arm}

if [ "$PLATFORM" = "arm" ]; then
    BUILD_DIR=build-arm
    AGORA_FLAG=-DLLJS_WITH_AGORA=ON

    echo "==> 前置检查 (arm + Agora)..."
    MISSING=""
    [ -f third_party/agora_sdk/include/agora_rtc_api.h ] || MISSING="$MISSING\n  - third_party/agora_sdk (声网 RTSA SDK)"
    [ -f third_party/rockchip_mpp/include/rockchip/rk_mpi.h ] || MISSING="$MISSING\n  - third_party/rockchip_mpp (RK MPP 头文件/库)"
    [ -f third_party/alsa/include/alsa/asoundlib.h ] || MISSING="$MISSING\n  - third_party/alsa (ALSA 头文件/库)"
    [ -f lib/aarch64/libmosquitto.so ] || MISSING="$MISSING\n  - lib/aarch64/libmosquitto.so (交叉编译 mosquitto)"
    if [ -n "$MISSING" ]; then
        echo "错误: 以下依赖未就绪:$MISSING"
        echo "先执行: ./scripts/prepare_agora_env.sh <板端IP> [root]"
        exit 1
    fi
    command -v aarch64-linux-gnu-g++ >/dev/null || {
        echo "错误: 未找到 aarch64-linux-gnu-g++ 交叉编译器"
        echo "Ubuntu 安装: sudo apt install g++-aarch64-linux-gnu"
        exit 1
    }
elif [ "$PLATFORM" = "x86" ]; then
    BUILD_DIR=build
    AGORA_FLAG=-DLLJS_WITH_AGORA=OFF
else
    echo "用法: ./scripts/build.sh [arm|x86]"
    exit 1
fi

echo "==> CMake 配置 ($PLATFORM, $BUILD_DIR)..."
cmake -S . -B "$BUILD_DIR" -DBUILD_PLATFORM="$PLATFORM" $AGORA_FLAG

echo "==> 编译..."
cmake --build "$BUILD_DIR" -j"$(nproc)"

BIN="$BUILD_DIR/lljs_ctrl"
echo ""
echo "═══════════════════════════════════════════════════"
echo "编译成功: $BIN"
[ "$PLATFORM" = "arm" ] && echo "部署:     ./scripts/deploy.sh <user>@<板端IP>"
echo ""
echo "快速验证:"
echo "  校验配置: $BIN --check-config -c config/config.yaml"
echo "  查看配置: $BIN --dump-config  -c config/config.yaml"
echo "  本机启动: ./scripts/run.sh config/config.yaml"
echo "  帮助:     $BIN --help"
echo "═══════════════════════════════════════════════════"
