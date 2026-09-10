import tkinter as tk

class FullScreenApp:
    def __init__(self, root):
        self.root = root
        
        # 設定主視窗全螢幕
        self.root.attributes("-fullscreen", True)
        self.root.configure(bg='#ffffff')
        
        # 綁定 Escape 鍵，方便退出
        self.root.bind("<Escape>", lambda e: self.root.quit())
        
        # == 改變作法：在同一個全螢幕視窗內，建立一個可以拖曳的 Frame ==
        # 這樣就保證絕對不會被全螢幕蓋住
        self.control_frame = tk.Frame(self.root, bg='#e0e0e0', bd=2, relief=tk.RAISED)
        # 透過 place() 放在絕對座標，初始位置 (100, 100)
        self.control_frame.place(x=100, y=100, width=250, height=80)
        
        # 建立一個標題列 (Label)，作為滑鼠拖曳的「把手」
        self.drag_handle = tk.Label(self.control_frame, text="亮度控制 (按住這裡拖曳)", bg='gray', fg='white', cursor="fleur")
        self.drag_handle.pack(fill=tk.X)
        
        # 綁定滑鼠事件以實現拖曳
        self.drag_handle.bind("<ButtonPress-1>", self.on_drag_start)
        self.drag_handle.bind("<B1-Motion>", self.on_drag_motion)
        
        # 建立滑桿
        self.slider = tk.Scale(
            self.control_frame, 
            from_=0, to=255, 
            orient=tk.HORIZONTAL,
            bg='#e0e0e0',
            highlightthickness=0, # 去除邊框
            command=self.update_brightness
        )
        self.slider.pack(fill=tk.BOTH, expand=True, padx=5, pady=0)
        self.slider.set(255) # 預設數值 255

    def on_drag_start(self, event):
        # 記錄滑鼠點下時，相對於 drag_handle 的座標
        self.drag_start_x = event.x
        self.drag_start_y = event.y

    def on_drag_motion(self, event):
        # 計算拖曳後的新座標 (原本的 Frame X, Y 加上滑鼠的偏移量)
        x = self.control_frame.winfo_x() - self.drag_start_x + event.x
        y = self.control_frame.winfo_y() - self.drag_start_y + event.y
        # 更新 Frame 的位置
        self.control_frame.place(x=x, y=y)

    def update_brightness(self, val):
        """ 當滑桿數值變動時，更新主視窗的背景顏色 """
        v = int(val)
        hex_color = f'#{v:02x}{v:02x}{v:02x}'
        self.root.configure(bg=hex_color)

if __name__ == "__main__":
    root = tk.Tk()
    app = FullScreenApp(root)
    root.mainloop()
