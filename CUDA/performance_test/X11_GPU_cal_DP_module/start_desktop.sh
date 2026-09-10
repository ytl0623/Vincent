#!/bin/bash
# 用法: ./start_desktop.sh <寬度> <高度>

WIDTH=${1:-1092}
HEIGHT=${2:-360}
CONF_FILE="/tmp/custom_xorg.conf.dummy"

echo "[系統] 正在產生解析度為 ${WIDTH}x${HEIGHT} 的 Xorg 設定檔..."

TIMING=$(cvt $WIDTH $HEIGHT 60 | grep Modeline | cut -d ' ' -f 4-)

# 動態寫入設定檔
cat <<EOF > $CONF_FILE
Section "Device"
    Identifier  "Configured Video Device"
    Driver      "dummy"
    VideoRam    256000
    Option      "SWcursor" "True"
EndSection

Section "Monitor"
    Identifier  "Configured Monitor"
    HorizSync   15.0-100.0
    VertRefresh 15.0-200.0
    Modeline "${WIDTH}x${HEIGHT}" $TIMING
EndSection

Section "Screen"
    Identifier  "Default Screen"
    Monitor     "Configured Monitor"
    Device      "Configured Video Device"
    DefaultDepth 24
    SubSection "Display"
        Depth 24
        Modes "${WIDTH}x${HEIGHT}"
    EndSubSection
EndSection
EOF

echo "[系統] 重啟 Xorg 虛擬桌面..."
sudo pkill Xorg
sleep 1

sudo Xorg :1 -noreset +extension GLX +extension RANDR +extension RENDER -config $CONF_FILE &
sleep 2

export DISPLAY=:1
xhost +
#dbus-launch xfce4-session &
runuser -l "vincent" -c "export DISPLAY=:1 && dbus-launch xfce4-session &"

echo "[系統] 虛擬桌面啟動完畢！解析度已鎖定：${WIDTH}x${HEIGHT}"