#!/bin/bash
# 用法: ./start_desktop.sh <寬度> <高度>

WIDTH=${1:-1092}
HEIGHT=${2:-360}
CONF_FILE="/tmp/custom_xorg.conf.dummy"

echo "[系統] 清除 XFCE 螢幕記憶檔，避免 xfsettingsd 干擾..."
rm -f /home/auo/.config/xfce4/xfconf/xfce-perchannel-xml/displays.xml

echo "[系統] 正在產生解析度為 ${WIDTH}x${HEIGHT} 的 Xorg 設定檔..."

# 讓 cvt 先算出標準時序，但它會偷改寬度成 8 的倍數 (1096)
TIMING=$(cvt $WIDTH $HEIGHT 60 | grep Modeline | cut -d ' ' -f 4-)
# 抓出被偷改的寬度，強制替換回你指定的真實寬度 (1092)
ACTUAL_WIDTH=$(echo "$TIMING" | awk '{print $2}')
TIMING=$(echo "$TIMING" | sed "s/$ACTUAL_WIDTH/$WIDTH/")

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

# 啟動原本有支援滑鼠鍵盤的 Xorg Dummy
sudo Xorg :1 -noreset +extension GLX +extension RANDR +extension RENDER -config $CONF_FILE &
sleep 2

export DISPLAY=:1
xhost +

echo "[系統] 強制鎖定 xrandr 畫面大小為 ${WIDTH}x${HEIGHT}..."
# 關鍵：在啟動 XFCE 之前，強制 xrandr 鎖定畫面大小
xrandr --output default --mode ${WIDTH}x${HEIGHT}

# 啟動 XFCE 桌面
runuser -l "auo" -c "export DISPLAY=:1 && dbus-launch xfce4-session &"

echo "[系統] 虛擬桌面啟動完畢！解析度已鎖定：${WIDTH}x${HEIGHT}"
