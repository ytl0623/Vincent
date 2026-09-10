import asyncio
import subprocess
from bless import (
    BlessServer,
    BlessGATTCharacteristic,
    GATTCharacteristicProperties,
    GATTAttributePermissions
)

CMD_KILL = "sudo killall -9 X11_GPU_cal_DP_module"
CMD_DEMO = "sudo /home/auo/Desktop/Demo/X11_GPU_to_DP/run_demo.sh > /dev/null 2>&1 &"
CMD_DEFAULT = "sudo /home/auo/Desktop/Demo/X11_GPU_to_DP_default/run_default.sh > /dev/null 2>&1 &"

SERVICE_UUID = '6E400001-B5A3-F393-E0A9-E50E24DCCA9E'
CHAR_UUID    = '6E400002-B5A3-F393-E0A9-E50E24DCCA9E'

# 讀取請求的防呆回覆
def read_request(characteristic: BlessGATTCharacteristic, **kwargs) -> bytearray:
    return bytearray(b"Ready")

def write_request(characteristic: BlessGATTCharacteristic, value, **kwargs):
    try:
        # 第一道防線：什麼都不做，先看原貌！
        print(f"\n[Debug] 收到原始資料: {value} (型態: {type(value)})")
        
        # 第二道防線：安全轉型與解碼
        if value is None:
            print("收到空資料 (None)")
            return
            
        if isinstance(value, (bytes, bytearray)):
            raw_str = value.decode('utf-8', errors='ignore')
        else:
            raw_str = str(value)

        
        command = raw_str.replace('\x00', '').replace('"', '').replace("'", "").strip().lower()
        command = command.replace('[', '').replace(']', '')
        
        print(f"指令: {repr(command)}")
        
        
        if command == 'kill':
            print("執行 KILL 指令...")
            subprocess.Popen(CMD_KILL, shell=True, start_new_session=True)
            
        elif command == 'demo':
            print("執行 DEMO 指令...")
            subprocess.Popen(CMD_DEMO, shell=True, start_new_session=True)
            
        elif command == 'default':
            print("執行 DEFAULT 指令...")
            subprocess.Popen(CMD_DEFAULT, shell=True, start_new_session=True)
            
        else:
            print("未知指令，不做任何事。")
            
    except Exception as e:
        # 這樣就算解碼失敗，我們也能看到到底錯在哪裡！
        print(f"解析或執行時發生錯誤: {e}")

async def main():
    print("正在初始化現代化 BLE 伺服器...")
    # 建立 BLE 伺服器實例
    server = BlessServer(name="Jetson-Demo")

    # 綁定回呼函式
    server.read_request_func = read_request
    server.write_request_func = write_request

    print("建立服務與特徵值...")
    await server.add_new_service(SERVICE_UUID)

    # 開放讀寫權限
    char_flags = (
        GATTCharacteristicProperties.write |
        GATTCharacteristicProperties.write_without_response |
        GATTCharacteristicProperties.read
    )
    permissions = (
        GATTAttributePermissions.writeable |
        GATTAttributePermissions.readable
    )

    await server.add_new_characteristic(
        SERVICE_UUID,
        CHAR_UUID,
        char_flags,
        None,
        permissions
    )

    print("開始廣播 Jetson-Demo ...")
    await server.start()
    print("BLE 伺服器已完美就緒！等待 APP 連線...")

    # 讓程式持續在背景監聽
    await asyncio.sleep(999999999)

if __name__ == '__main__':
    loop = asyncio.new_event_loop()
    asyncio.set_event_loop(loop)
    try:
        # 用 sudo 執行才能擁有註冊 D-Bus BLE 服務的權限
        loop.run_until_complete(main())
    except KeyboardInterrupt:
        print("\n伺服器已安全關閉。")