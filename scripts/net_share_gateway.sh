#!/bin/bash

# 1. 等待网络初始化
sleep 1

# 2. 获取 eth0 的 IPv4 地址
ETH0_IP=$(ip -4 addr show eth0 | awk '/inet / {print $2}' | cut -d/ -f1)

# 3. 如果 eth0 没有 192.168.88.X 的地址，强制配置静态 IP
if [[ "$ETH0_IP" != 192.168.88.* ]]; then
    echo "$(date) eth0 IP ($ETH0_IP) is not in 192.168.88.X. Setting static IP 192.168.88.100..."
    
    # 确保网卡处于 UP 状态
    ip link set eth0 up
    
    # 强制添加 IP 地址
    ip addr add 192.168.88.100/24 dev eth0 2>/dev/null
    
    # 等待 1 秒让系统识别
    sleep 1
    
    # 重新获取 IP 确认
    ETH0_IP=$(ip -4 addr show eth0 | awk '/inet / {print $2}' | cut -d/ -f1)
    
    if [[ "$ETH0_IP" == 192.168.88.* ]]; then
        echo "$(date) Successfully configured eth0 IP to $ETH0_IP"
    else
        echo "$(date) Failed to configure eth0 IP. Exiting."
        exit 1
    fi
fi

echo "$(date) eth0 IP is $ETH0_IP, configure routing..."

# 开启内核 IP 转发
sysctl -w net.ipv4.ip_forward=1

# ==========================================
# NAT 规则配置 (将内网 IP 转换为外网出口 IP)
# ==========================================
# 允许局域网访问 WiFi 外网
iptables -t nat -C POSTROUTING -s 192.168.88.0/24 -o wlan0 -j MASQUERADE 2>/dev/null || \
iptables -t nat -A POSTROUTING -s 192.168.88.0/24 -o wlan0 -j MASQUERADE

# 【新增】允许局域网访问 4G 外网
iptables -t nat -C POSTROUTING -s 192.168.88.0/24 -o wwan0 -j MASQUERADE 2>/dev/null || \
iptables -t nat -A POSTROUTING -s 192.168.88.0/24 -o wwan0 -j MASQUERADE

# 原有的 eth0 全局 MASQUERADE (保留，以防有些特殊流需要伪装)
iptables -t nat -C POSTROUTING -o eth0 -j MASQUERADE 2>/dev/null || \
iptables -t nat -A POSTROUTING -o eth0 -j MASQUERADE

# ==========================================
# FORWARD 转发规则配置 (允许数据包穿过防火墙)
# ==========================================
# 建立已连接和已建立连接相关的状态跟踪，减少后续规则匹配压力
iptables -C FORWARD -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT

# 允许 eth0 (局域网) 访问外网 (wlan0 和 wwan0)
iptables -C FORWARD -i eth0 -o wlan0 -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -i eth0 -o wlan0 -j ACCEPT

iptables -C FORWARD -i eth0 -o wwan0 -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -i eth0 -o wwan0 -j ACCEPT

# ==========================================
# 端口映射 (DNAT) 规则配置
# ==========================================
# 8080 -> 192.168.88.88:80
iptables -t nat -C PREROUTING -i wlan0 -p tcp --dport 8080 -j DNAT --to-destination 192.168.88.88:80 2>/dev/null || \
iptables -t nat -A PREROUTING -i wlan0 -p tcp --dport 8080 -j DNAT --to-destination 192.168.88.88:80

iptables -C FORWARD -i wlan0 -o eth0 -p tcp --dport 80 -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -i wlan0 -o eth0 -p tcp --dport 80 -j ACCEPT

# 8554 -> 192.168.88.88:554
iptables -t nat -C PREROUTING -i wlan0 -p tcp --dport 8554 -j DNAT --to-destination 192.168.88.88:554 2>/dev/null || \
iptables -t nat -A PREROUTING -i wlan0 -p tcp --dport 8554 -j DNAT --to-destination 192.168.88.88:554

iptables -C FORWARD -i wlan0 -o eth0 -p tcp --dport 554 -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -i wlan0 -o eth0 -p tcp --dport 554 -j ACCEPT

# ==========================================
# 返回流量放行 (关键：如果没有这两条，端口映射会通不了)
# ==========================================
iptables -C FORWARD -i eth0 -o wlan0 -p tcp --sport 80 -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -i eth0 -o wlan0 -p tcp --sport 80 -j ACCEPT

iptables -C FORWARD -i eth0 -o wlan0 -p tcp --sport 554 -j ACCEPT 2>/dev/null || \
iptables -A FORWARD -i eth0 -o wlan0 -p tcp --sport 554 -j ACCEPT

echo "$(date) iptables configuration completed."

