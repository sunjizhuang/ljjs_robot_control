#include "keyboard_control.h"
#include "config/config.h"
#include "config/yaml_config.h"
#include "control/input_adapter.h"

#include <termios.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <poll.h>

KeyboardController::KeyboardController(CmdTranslator* translator, TcpServer* server, TcpControlClient* client)
    : translator_(translator), server_(server), client_(client) {}

KeyboardController::~KeyboardController()
{
    stop();
    disableRawMode();
}

void KeyboardController::enableRawMode()
{
    if (raw_mode_) return;

    tcgetattr(STDIN_FILENO, &orig_termios_);
    struct termios raw = orig_termios_;

    raw.c_lflag &= ~(ECHO | ICANON | ISIG);
    raw.c_iflag &= ~(IXON | ICRNL);
    /* 保留 OPOST：让终端自动 \n→\r\n，避免 HUD 边框错位 */
    raw.c_cc[VMIN]  = 0;
    raw.c_cc[VTIME] = 0;

    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    raw_mode_ = true;
}

void KeyboardController::disableRawMode()
{
    if (!raw_mode_) return;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios_);
    raw_mode_ = false;
}

void KeyboardController::run()
{
    running_ = true;

    /* 启动 joy_control 发送线程 */
    joy_thread_ = std::thread(&KeyboardController::joySendThread, this);

    /* 启动状态显示线程 */
    display_thread_ = std::thread(&KeyboardController::statusDisplayThread, this);

    enableRawMode();

    LOG_INFO("键盘控制已启动，按 Tab 切换设备，按 H 查看帮助，Q 退出");

    char c;
    while (running_) {
        struct pollfd pfd;
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int rc = poll(&pfd, 1, 100);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            ssize_t n = read(STDIN_FILENO, &c, 1);
            if (n == 1) {
                handleLocalKey(c);
            }
        }
    }

    /* 退出时停止机器人 */
    translator_->resetVelocity();
    IDeviceDriver* dev = translator_->getActiveDevice();
    if (dev && dev->isConnected()) {
        dev->joyControl(0, 0);
    }

    disableRawMode();

    if (joy_thread_.joinable()) joy_thread_.join();
    if (display_thread_.joinable()) display_thread_.join();
}

void KeyboardController::stop()
{
    running_ = false;
}

void KeyboardController::handleLocalKey(char c)
{
    /* Tab 键 → 切换设备 */
    if (c == '\t') {
        std::string next = translator_->switchToNextDevice();
        return;
    }

    /* 获取当前激活设备类型，用于按键映射 */
    std::string dev_type = translator_->getActiveDeviceType();

    /* 本地按键解析 (设备感知) */
    InputCommand cmd = InputAdapter::parse(std::string(1, c), "local", dev_type);

    /* M 键需要交互输入点位名称 (仅云迹) */
    if (cmd.type == InputCommand::KEY_MOVE) {
        disableRawMode();
        printf("\n请输入目标点位名称: ");
        fflush(stdout);
        std::string name;
        std::getline(std::cin, name);
        if (!name.empty()) {
            cmd.marker = name;
            translator_->execute(cmd);
        }
        enableRawMode();
        return;
    }

    /* Q 键退出 */
    if (cmd.type == InputCommand::KEY_QUIT) {
        LOG_INFO("正在退出...");
        translator_->execute(cmd);
        running_ = false;
        return;
    }

    translator_->execute(cmd);
}

void KeyboardController::handleRemoteCommand(const std::string& cmd_text, int client_fd)
{
    (void)client_fd;
    std::string source = "remote";
    if (server_) {
        auto clients = server_->getClientList();
        if (!clients.empty()) source = clients[0];
    } else if (client_) {
        source = "server:" + client_->getServerAddress();
    }
    handleRemoteCommandFrom(cmd_text, source);
}

void KeyboardController::handleRemoteCommandFrom(const std::string& cmd_text,
                                                   const std::string& source)
{
    /* 前置过滤器: av_* 等 Agora 指令在此被拦截处理, 不进入设备指令链 */
    if (command_filter_ && command_filter_(cmd_text, source)) {
        return;
    }

    /* 所有网络入口最终都走同一条 InputAdapter → CmdTranslator 链路。 */
    std::string dev_type = translator_->getActiveDeviceType();
    InputCommand cmd = InputAdapter::parse(cmd_text, source, dev_type);

    if (cmd.type == InputCommand::UNKNOWN) {
        LOG_WARN("[%s] 未知指令: %s", source.c_str(), cmd_text.c_str());
        return;
    }

    LOG_INFO("[%s] 指令: %s", source.c_str(), InputAdapter::toString(cmd).c_str());

    /* 远程退出指令不做处理（仅本地 Q 键退出） */
    if (cmd.type == InputCommand::KEY_QUIT) {
        LOG_INFO("[%s] 远程退出指令已忽略（仅本地可退出）", source.c_str());
        return;
    }

    translator_->execute(cmd);
}

void KeyboardController::joySendThread()
{
    while (running_) {
        if (translator_->isJoyActive()) {
            IDeviceDriver* dev = translator_->getActiveDevice();
            if (dev && dev->isConnected()) {
                /* 仅云迹需要周期发送 joy_control */
                if (dev->getDeviceType() == "yunji") {
                    double lin = translator_->getLinear();
                    double ang = translator_->getAngular();
                    dev->joyControl(lin, ang);
                }
            }
        }
        usleep(g_config.joySendIntervalMs() * 1000);
    }
}

void KeyboardController::statusDisplayThread()
{
    /* 订阅所有已连接的云迹设备状态（副作用必须保留: 云迹遥测依赖此订阅） */
    for (auto& name : translator_->getDeviceNames()) {
        IDeviceDriver* dev = translator_->getDevice(name);
        if (dev && dev->isConnected() && dev->getDeviceType() == "yunji") {
            dev->subscribeStatus(g_config.status_poll_hz);
        }
    }

    /* HUD 图形已禁用: 不再每 500ms 清屏重画边框。
     * 日志仍走 stderr 并保留颜色码，前台运行与重定向到文件看到的内容一致，
     * 便于 journalctl / 日志文件直接查看。订阅完成后线程立即退出。 */
}

void KeyboardController::printHelp()
{
    /* 帮助已在 CmdTranslator::execute() 中处理 */
}
