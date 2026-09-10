import tkinter as tk

is_panel_visible = True

def toggle_panel(event):
    global is_panel_visible
    if is_panel_visible:
        control_panel.pack_forget()  # 隱藏面板
    else:
        control_panel.pack(side=tk.RIGHT, fill=tk.Y)  # 重新顯示面板
    is_panel_visible = not is_panel_visible

def update_color(*args):
    try:
        # 取得輸入的值，若為空或非數字則預設為 0
        r_val = r_var.get() or "0"
        g_val = g_var.get() or "0"
        b_val = b_var.get() or "0"

        r = int(r_val)
        g = int(g_val)
        b = int(b_val)

        # 限制在 0-255 範圍
        r = max(0, min(255, r))
        g = max(0, min(255, g))
        b = max(0, min(255, b))

        # 轉換為 16 進位色碼
        hex_color = f'#{r:02x}{g:02x}{b:02x}'

        # 1. 更新全螢幕/各區塊背景顏色
        root.config(bg=hex_color)
        color_display.config(bg=hex_color)
        control_panel.config(bg=hex_color)

        # 2. 計算亮度並決定文字顏色 (黑或白)
        # 使用亮度公式：Y = 0.299R + 0.587G + 0.114B
        brightness = (r * 0.299 + g * 0.587 + b * 0.114)
        text_color = "black" if brightness > 128 else "white"

        # 3. 更新右側控制欄所有標籤的顏色
        for label in labels:
            label.config(bg=hex_color, fg=text_color)

    except ValueError:
        pass

# 建立主視窗
root = tk.Tk()
root.title("RGB 全畫面顏色檢視器")
root.geometry("800x500")

# 綁定左 Ctrl 或右 Ctrl 來開關面板
root.bind('<Control_L>', toggle_panel)
root.bind('<Control_R>', toggle_panel)
# 綁定按鍵 "ESC" 來關閉程式
root.bind('<Escape>', lambda event: root.destroy())

# --- 左側與其餘區域：純顏色顯示 ---
color_display = tk.Frame(root, bg="#000000")
color_display.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)

# --- 右側：工作控制欄 ---
control_panel = tk.Frame(root, width=200, bg="#000000", padx=30, pady=20)
control_panel.pack(side=tk.RIGHT, fill=tk.Y)
control_panel.pack_propagate(False)

# 綁定變數
r_var = tk.StringVar(value="0")
g_var = tk.StringVar(value="0")
b_var = tk.StringVar(value="0")

r_var.trace_add("write", update_color)
g_var.trace_add("write", update_color)
b_var.trace_add("write", update_color)

# 用來存放標籤物件以便統一同色
labels = []

# 建立右側輸入介面
l_r = tk.Label(control_panel, text="R (0-255):", font=("Arial", 11, "bold"))
l_r.pack(pady=(50, 5), anchor="w")
labels.append(l_r)
tk.Entry(control_panel, textvariable=r_var, width=10).pack(fill=tk.X)

l_g = tk.Label(control_panel, text="G (0-255):", font=("Arial", 11, "bold"))
l_g.pack(pady=(20, 5), anchor="w")
labels.append(l_g)
tk.Entry(control_panel, textvariable=g_var, width=10).pack(fill=tk.X)

l_b = tk.Label(control_panel, text="B (0-255):", font=("Arial", 11, "bold"))
l_b.pack(pady=(20, 5), anchor="w")
labels.append(l_b)
tk.Entry(control_panel, textvariable=b_var, width=10).pack(fill=tk.X)

# 初始化顏色
update_color()

root.mainloop()