import tkinter as tk
from tkinter import filedialog, messagebox
import sys
import os
import struct
import socket
import threading

DEFAULT_PORT = 18888
SPECIAL_GRAYS = [24, 32, 64, 96, 128, 192, 224]
PRESET_GRAYS = [0, 24, 32, 64, 96, 128, 192, 224, 255]

BG = "#111318"
PANEL = "#1b1f27"
CARD = "#242933"
TEXT = "#f4f6f8"
MUTED = "#9ca5b1"
BORDER = "#343b47"
WHITE = "#ffffff"
ACCENTS = {"R": "#ff5c5c", "G": "#55d66b", "B": "#4d9cff"}


def load_bmp_as_photoimage(filepath):
    try:
        from PIL import Image, ImageTk
        img = Image.open(filepath)
        return ImageTk.PhotoImage(img), img.width, img.height
    except Exception:
        pass

    with open(filepath, "rb") as f:
        data = f.read()
    if len(data) < 54 or data[:2] != b"BM":
        raise ValueError(f"不是有效的 BMP 檔案: {filepath}")

    offset = struct.unpack("<I", data[10:14])[0]
    w = struct.unpack("<i", data[18:22])[0]
    h = struct.unpack("<i", data[22:26])[0]
    bpp = struct.unpack("<H", data[28:30])[0]
    compression = struct.unpack("<I", data[30:34])[0]
    if compression != 0:
        raise ValueError(f"不支援壓縮格式的 BMP (compression={compression})")

    top_down = h < 0
    abs_h, abs_w = abs(h), abs(w)
    row_stride = ((abs_w * bpp + 31) // 32) * 4
    pixel_data = data[offset:]
    rgb_rows = []

    if bpp == 24:
        for y in range(abs_h):
            row_idx = y if top_down else abs_h - 1 - y
            row = pixel_data[row_idx * row_stride:row_idx * row_stride + abs_w * 3]
            rgb = bytearray(abs_w * 3)
            rgb[0::3], rgb[1::3], rgb[2::3] = row[2::3], row[1::3], row[0::3]
            rgb_rows.append(bytes(rgb))
    elif bpp == 32:
        for y in range(abs_h):
            row_idx = y if top_down else abs_h - 1 - y
            row = pixel_data[row_idx * row_stride:row_idx * row_stride + abs_w * 4]
            rgb = bytearray(abs_w * 3)
            rgb[0::3], rgb[1::3], rgb[2::3] = row[2::4], row[1::4], row[0::4]
            rgb_rows.append(bytes(rgb))
    elif bpp == 8:
        palette = data[54:offset]
        for y in range(abs_h):
            row_idx = y if top_down else abs_h - 1 - y
            row = pixel_data[row_idx * row_stride:row_idx * row_stride + abs_w]
            rgb = bytearray(abs_w * 3)
            for x, idx in enumerate(row):
                p = idx * 4
                if p + 3 <= len(palette):
                    rgb[x*3:x*3+3] = bytes((palette[p+2], palette[p+1], palette[p]))
            rgb_rows.append(bytes(rgb))
    else:
        raise ValueError(f"不支援的 BMP 色深: {bpp} bpp")

    ppm = f"P6\n{abs_w} {abs_h}\n255\n".encode("ascii") + b"".join(rgb_rows)
    return tk.PhotoImage(data=ppm, format="PPM"), abs_w, abs_h


def resolve_bmp_path(target):
    target = str(target).strip().strip('"').strip("'")
    if not target:
        return None

    candidates = []
    if target.isdigit():
        idx = int(target)
        candidates += [
            f"./test/{idx}.bmp",
            f"/home/auo/Desktop/CDMC/one_SPI/test/{idx}.bmp",
            f"/home/auo/Desktop/CDMC/one_SPI/{idx}.bmp",
            f"./{idx}.bmp", f"test/{idx}.bmp",
        ]
    else:
        candidates += [
            target, f"./test/{target}",
            f"./test/{target}.bmp" if not target.lower().endswith(".bmp") else f"./test/{target}",
            f"./{target}",
            f"./{target}.bmp" if not target.lower().endswith(".bmp") else f"./{target}",
            f"/home/auo/Desktop/CDMC/one_SPI/test/{target}",
            f"/home/auo/Desktop/CDMC/one_SPI/{target}",
        ]

    script_dir = os.path.dirname(os.path.abspath(__file__))
    candidates += [os.path.join(script_dir, c) for c in candidates if not os.path.isabs(c)]
    for c in candidates:
        if os.path.isfile(c):
            return os.path.abspath(c)
    return None


class MarkedSlider(tk.Frame):
    def __init__(self, parent, from_=0, to=255, special_values=None,
                 command=None, bg=PANEL, accent_color="#4d9cff", snap_dist=3, **kwargs):
        super().__init__(parent, bg=bg, **kwargs)
        self.from_, self.to = from_, to
        self.special_values = special_values or SPECIAL_GRAYS
        self.accent_color = accent_color
        self.command = command
        self.snap_dist = snap_dist
        self._val = 0
        self._internal = False

        self.slider = tk.Scale(
            self, from_=from_, to=to, orient=tk.HORIZONTAL,
            bg=bg, fg=MUTED, troughcolor="#3a414d",
            activebackground=accent_color, highlightthickness=0,
            bd=0, showvalue=False, sliderlength=18, width=12,
            relief=tk.FLAT, command=self._on_scale
        )
        self.slider.pack(fill=tk.X)

        self.canvas = tk.Canvas(self, height=25, bg=bg, highlightthickness=0)
        self.canvas.pack(fill=tk.X)
        self.canvas.bind("<Configure>", lambda e: self.draw_ticks())
        self.canvas.bind("<Button-1>", self._on_canvas_click)
        self.canvas.bind("<Motion>", self._on_motion)
        self.canvas.bind("<Leave>", lambda e: self.canvas.config(cursor=""))

    def _snap(self, v):
        return min(self.special_values, key=lambda x: abs(v-x)) if any(
            abs(v-x) <= self.snap_dist for x in self.special_values) else v

    def _on_scale(self, value):
        if self._internal:
            return
        v = self._snap(int(float(value)))
        if v != int(float(value)):
            self._internal = True
            self.slider.set(v)
            self._internal = False
        self._val = v
        self.draw_ticks()
        if self.command:
            self.command(v)

    def _on_canvas_click(self, event):
        try:
            coords = [(abs(event.x - self.slider.coords(v)[0]), v)
                      for v in self.special_values if self.slider.coords(v)]
            if coords and min(coords)[0] <= 18:
                self.set(min(coords)[1])
                return
            v = int(self.slider.tk.call(self.slider._w, "get", event.x, 0))
            self.set(self._snap(v))
        except Exception:
            pass

    def _on_motion(self, event):
        near = any(self.slider.coords(v) and abs(event.x-self.slider.coords(v)[0]) <= 14
                   for v in self.special_values)
        self.canvas.config(cursor="hand2" if near else "")

    def draw_ticks(self):
        self.canvas.delete("all")
        if self.slider.winfo_width() <= 1:
            return
        a, b = self.slider.coords(self.from_), self.slider.coords(self.to)
        if not a or not b:
            return
        self.canvas.create_line(a[0], 3, b[0], 3, fill=BORDER)
        for i, v in enumerate(self.special_values):
            c = self.slider.coords(v)
            if not c:
                continue
            x = c[0]
            active = self._val == v
            y2, ty = (8, 15) if i % 2 == 0 else (16, 23)
            color = self.accent_color if active else MUTED
            self.canvas.create_line(x, 3, x, y2, fill=color, width=2 if active else 1)
            self.canvas.create_text(x, ty, text=str(v), fill=color,
                                    font=("TkDefaultFont", 8, "bold" if active else "normal"))

    def get(self):
        return self._val

    def set(self, value):
        self._val = max(self.from_, min(self.to, int(value)))
        self._internal = True
        self.slider.set(self._val)
        self._internal = False
        self.draw_ticks()
        if self.command:
            self.command(self._val)


class Tooltip:
    def __init__(self, widget, text):
        self.widget = widget
        self.text = text
        self.tip = None
        self.widget.bind("<Enter>", self.enter, add="+")
        self.widget.bind("<Leave>", self.leave, add="+")
        self.widget.bind("<ButtonPress>", self.leave, add="+")

    def enter(self, event=None):
        if self.tip or not self.text:
            return
        x = max(10, self.widget.winfo_rootx() + (self.widget.winfo_width() // 2) - 30)
        y = self.widget.winfo_rooty() + self.widget.winfo_height() + 6
        if y + 30 > self.widget.winfo_screenheight():
            y = self.widget.winfo_rooty() - 30
        self.tip = tw = tk.Toplevel(self.widget)
        tw.wm_overrideredirect(True)
        tw.wm_geometry(f"+{x}+{y}")
        tw.attributes("-topmost", True)
        lbl = tk.Label(tw, text=self.text, bg="#1b1f27", fg="#f4f6f8",
                       font=("TkDefaultFont", 8), relief=tk.SOLID, bd=1,
                       highlightbackground="#343b47", highlightthickness=1,
                       padx=6, pady=3)
        lbl.pack()

    def leave(self, event=None):
        if self.tip:
            try:
                self.tip.destroy()
            except Exception:
                pass
            self.tip = None


class RGBFullscreenApp:

    def __init__(self, root, initial_r=0, initial_g=0, initial_b=0, hide_panel=False):
        self.root = root
        self.root.title("RGB 全畫面顏色檢視器")
        self.root.attributes("-fullscreen", True)
        self.root.configure(bg="#000000")
        self.root.bind("<Escape>", lambda e: self.on_close())
        self.root.bind("<F11>", self.toggle_fullscreen)
        self.root.bind("<Control_L>", self.toggle_panel)
        self.root.bind("<Control_R>", self.toggle_panel)
        self.root.bind("<Prior>", lambda e: self.step_special_gray(-1))
        self.root.bind("<Next>", lambda e: self.step_special_gray(1))
        self.root.bind("<bracketleft>", lambda e: self.step_special_gray(-1))
        self.root.bind("<bracketright>", lambda e: self.step_special_gray(1))
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)

        self._updating = True
        self._running = True
        self.server_sock = None
        self.is_showing_bmp = False
        self.current_bmp_photo = None

        self.r_var = tk.StringVar(value=str(max(0, min(255, int(initial_r)))))
        self.g_var = tk.StringVar(value=str(max(0, min(255, int(initial_g)))))
        self.b_var = tk.StringVar(value=str(max(0, min(255, int(initial_b)))))
        self.vars = {"R": self.r_var, "G": self.g_var, "B": self.b_var}
        self.sliders = {}

        self.image_label = tk.Label(root, bg="#000000")
        for target in (self.root, self.image_label):
            target.bind("<Button-1>", self.on_bg_click)
            target.bind("<Double-Button-1>", self.on_bg_click)
            target.bind("<Button-3>", self.on_bg_right_click)

        self._build_panel()
        if hide_panel:
            self.toggle_panel()
        self._updating = False
        self.update_color()

    def _label(self, parent, text, size=9, color=TEXT, bold=False):
        return tk.Label(parent, text=text, bg=parent.cget("bg"), fg=color,
                        font=("TkDefaultFont", size, "bold" if bold else "normal"))

    def _button(self, parent, text, command, width=None):
        b = tk.Button(parent, text=text, command=command, bg="#2b313c", fg=TEXT,
                      activebackground="#3a4250", activeforeground=WHITE,
                      relief=tk.FLAT, bd=0, cursor="hand2",
                      font=("TkDefaultFont", 9, "bold"), padx=8, pady=5)
        if width:
            b.config(width=width)
        return b

    def _build_panel(self):
        self.is_panel_visible = True
        self.panel_x, self.panel_y = 54, 54
        self.panel_w, self.panel_h = 500, 465

        self.control_frame = tk.Frame(self.root, bg=PANEL, highlightbackground=BORDER,
                                      highlightthickness=1)
        self.control_frame.place(x=self.panel_x, y=self.panel_y,
                                 width=self.panel_w, height=self.panel_h)

        header = tk.Frame(self.control_frame, bg="#20252e", height=52)
        header.pack(fill=tk.X)
        header.pack_propagate(False)
        title = tk.Label(header, text="RGB  COLOR  CONTROL", bg="#20252e", fg=TEXT,
                         font=("TkDefaultFont", 12, "bold"), anchor="w")
        title.pack(side=tk.LEFT, padx=16)

        btn_close = tk.Button(header, text="✕", command=self.on_close,
                              bg="#20252e", fg=MUTED, activebackground="#e81123",
                              activeforeground=WHITE, relief=tk.FLAT, bd=0,
                              cursor="hand2", font=("Segoe UI", 10, "bold"),
                              width=3, height=1)
        btn_close.pack(side=tk.RIGHT, padx=(2, 10), pady=11)
        btn_close.bind("<Enter>", lambda e: btn_close.config(bg="#e81123", fg=WHITE))
        btn_close.bind("<Leave>", lambda e: btn_close.config(bg="#20252e", fg=MUTED))
        Tooltip(btn_close, "關閉 (Esc)")

        btn_hide = tk.Button(header, text="─", command=self.hide_panel,
                             bg="#20252e", fg=MUTED, activebackground="#353c48",
                             activeforeground=WHITE, relief=tk.FLAT, bd=0,
                             cursor="hand2", font=("Segoe UI", 10, "bold"),
                             width=3, height=1)
        btn_hide.pack(side=tk.RIGHT, padx=(0, 2), pady=11)
        btn_hide.bind("<Enter>", lambda e: btn_hide.config(bg="#353c48", fg=WHITE))
        btn_hide.bind("<Leave>", lambda e: btn_hide.config(bg="#20252e", fg=MUTED))
        Tooltip(btn_hide, "隱藏面板 (點擊螢幕任意處或按 Ctrl 重新顯示)")

        sub = tk.Label(header, text="點擊螢幕/Ctrl：顯示面版", bg="#20252e",
                       fg=MUTED, font=("TkDefaultFont", 8))
        sub.pack(side=tk.RIGHT, padx=(0, 10))
        for w in (header, title, sub):
            w.bind("<ButtonPress-1>", self.on_drag_start)
            w.bind("<B1-Motion>", self.on_drag_motion)

        body = tk.Frame(self.control_frame, bg=PANEL, padx=16, pady=14)
        body.pack(fill=tk.BOTH, expand=True)

        self.preview = tk.Frame(body, bg="#000000", height=70,
                                highlightbackground=BORDER, highlightthickness=1)
        self.preview.pack(fill=tk.X, pady=(0, 12))
        self.preview.pack_propagate(False)
        self.preview_text = tk.Label(self.preview, text="", bg="#000000", fg=WHITE,
                                     font=("Consolas", 15, "bold"))
        self.preview_text.pack(expand=True)

        for ch in ("R", "G", "B"):
            row = tk.Frame(body, bg=CARD, padx=10, pady=6)
            row.pack(fill=tk.X, pady=3)
            tk.Label(row, text=ch, bg=CARD, fg=ACCENTS[ch],
                     font=("TkDefaultFont", 10, "bold"), width=2).pack(side=tk.LEFT)
            slider = MarkedSlider(row, special_values=SPECIAL_GRAYS,
                                  accent_color=ACCENTS[ch], bg=CARD,
                                  command=lambda v, c=ch: self.on_slider_change(c, v))
            slider.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=8)
            entry = tk.Entry(row, textvariable=self.vars[ch], width=4,
                             bg="#171a20", fg=TEXT, insertbackground=TEXT,
                             relief=tk.FLAT, justify="center",
                             font=("Consolas", 10, "bold"))
            entry.pack(side=tk.RIGHT, ipady=4)
            entry.bind("<Return>", lambda e, c=ch: self.normalize_entry(c))
            entry.bind("<FocusOut>", lambda e, c=ch: self.normalize_entry(c))
            slider.set(int(self.vars[ch].get()))
            self.sliders[ch] = slider

        preset = tk.Frame(body, bg=PANEL)
        preset.pack(fill=tk.X, pady=(10, 4))
        self._label(preset, "灰階快捷", 9, MUTED, True).pack(anchor="w", pady=(0, 5))
        self.preset_buttons = {}
        grid = tk.Frame(preset, bg=PANEL)
        grid.pack(fill=tk.X)
        for val in PRESET_GRAYS:
            b = self._button(grid, str(val), lambda v=val: self.set_grayscale(v))
            b.pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)
            self.preset_buttons[val] = b

        actions = tk.Frame(body, bg=PANEL)
        actions.pack(fill=tk.X, pady=(8, 3))
        self._button(actions, "1.bmp", lambda: self.show_bmp(1)).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)
        self._button(actions, "2.bmp", lambda: self.show_bmp(2)).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)
        self._button(actions, "3.bmp", lambda: self.show_bmp(3)).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)
        self._button(actions, "4.bmp", lambda: self.show_bmp(4)).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)
        self._button(actions, "純色", self.show_pure_color).pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)

        self.info_label = tk.Label(body, text="", bg=PANEL, fg=MUTED,
                                   font=("Consolas", 9), anchor="w")
        self.info_label.pack(fill=tk.X, pady=(8, 0))

    def on_drag_start(self, event):
        self.drag_start_x, self.drag_start_y = event.x, event.y

    def on_drag_motion(self, event):
        x = self.control_frame.winfo_x() - self.drag_start_x + event.x
        y = self.control_frame.winfo_y() - self.drag_start_y + event.y
        self.panel_x, self.panel_y = x, y
        self.control_frame.place(x=x, y=y)

    def toggle_panel(self, event=None):
        if self.is_panel_visible:
            self.panel_x, self.panel_y = self.control_frame.winfo_x(), self.control_frame.winfo_y()
            self.control_frame.place_forget()
        else:
            self.control_frame.place(x=self.panel_x, y=self.panel_y,
                                     width=self.panel_w, height=self.panel_h)
            self.control_frame.lift()
        self.is_panel_visible = not self.is_panel_visible

    def show_panel(self):
        if not self.is_panel_visible:
            self.toggle_panel()
        self.control_frame.lift()

    def hide_panel(self):
        if self.is_panel_visible:
            self.toggle_panel()

    def on_bg_click(self, event=None):
        if not self.is_panel_visible:
            self.show_panel()
            return "break"

    def on_bg_right_click(self, event=None):
        if event and str(event.widget).startswith(str(self.control_frame)):
            return
        self.toggle_panel()
        return "break"

    def toggle_fullscreen(self, event=None):
        self.root.attributes("-fullscreen", not self.root.attributes("-fullscreen"))

    def _exit_bmp(self):
        if self.is_showing_bmp:
            self.is_showing_bmp = False
            self.image_label.place_forget()

    def on_slider_change(self, ch, val):
        if self._updating:
            return
        self._exit_bmp()
        self._updating = True
        self.vars[ch].set(str(int(val)))
        self._updating = False
        self.update_color()

    def on_entry_change(self, ch):
        if self._updating:
            return
        try:
            v = max(0, min(255, int(self.vars[ch].get().strip())))
        except ValueError:
            return
        self.set_channel(ch, v)

    def set_channel(self, ch, v):
        self._exit_bmp()
        self._updating = True
        self.vars[ch].set(str(v))
        self.sliders[ch].set(v)
        self._updating = False
        self.update_color()

    def normalize_entry(self, ch):
        self.vars[ch].set(str(self.sliders[ch].get()))

    def set_rgb(self, r, g, b):
        try:
            vals = [max(0, min(255, int(x))) for x in (r, g, b)]
        except (TypeError, ValueError):
            return
        self._exit_bmp()
        self._updating = True
        for ch, v in zip(("R", "G", "B"), vals):
            self.vars[ch].set(str(v))
            self.sliders[ch].set(v)
        self._updating = False
        self.update_color()

    def set_grayscale(self, v):
        self.set_rgb(v, v, v)

    def step_special_gray(self, direction):
        cur = self.sliders["R"].get()
        values = PRESET_GRAYS
        candidates = [v for v in values if v > cur] if direction > 0 else [v for v in values if v < cur]
        self.set_grayscale(candidates[0] if direction > 0 and candidates else
                           candidates[-1] if direction < 0 and candidates else
                           (values[0] if direction > 0 else values[-1]))

    def highlight_presets(self, r, g, b):
        gray = r == g == b
        for val, btn in self.preset_buttons.items():
            if gray and val == r:
                btn.config(bg="#4d9cff", fg=WHITE, relief=tk.SUNKEN)
            else:
                btn.config(bg="#2b313c", fg=TEXT, relief=tk.FLAT)

    def update_color(self):
        try:
            r, g, b = [max(0, min(255, int(self.vars[c].get() or 0))) for c in ("R", "G", "B")]
        except ValueError:
            return
        hex_color = f"#{r:02X}{g:02X}{b:02X}"
        self.root.configure(bg=hex_color)
        self.preview.configure(bg=hex_color)
        self.preview_text.configure(bg=hex_color, fg=("#111318" if (r+g+b)/3 > 175 else WHITE))
        self.preview_text.config(text=hex_color)
        tag = f"  • 特殊灰階 {r}" if r == g == b and r in SPECIAL_GRAYS else ""
        self.info_label.config(text=f"RGB  {r:3d}  {g:3d}  {b:3d}    |    HEX  {hex_color}{tag}")
        self.highlight_presets(r, g, b)

    def show_bmp(self, target):
        path = resolve_bmp_path(target)
        if not path:
            self.info_label.config(text=f"找不到 BMP：{target}")
            return False
        try:
            photo, w, h = load_bmp_as_photoimage(path)
            self.current_bmp_photo = photo
            self.is_showing_bmp = True
            self.image_label.configure(image=photo, bg="#000000")
            self.image_label.place(x=0, y=0, relwidth=1, relheight=1)
            self.image_label.lift()
            if self.is_panel_visible:
                self.control_frame.lift()
            self.info_label.config(text=f"BMP  {os.path.basename(path)}    {w} × {h}")
            return True
        except Exception as e:
            self.info_label.config(text=f"BMP 載入失敗：{e}")
            return False

    def show_pure_color(self):
        self._exit_bmp()
        self.update_color()

    def on_close(self):
        self._running = False
        if self.server_sock:
            try: self.server_sock.close()
            except Exception: pass
        self.root.destroy()

    def start_ipc_server(self, host="127.0.0.1", port=DEFAULT_PORT):
        self.server_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self.server_sock.bind((host, port))
            self.server_sock.listen(5)
            self.server_sock.settimeout(0.5)
        except Exception as e:
            print(f"[RGB_tool] IPC server bind error: {e}")
            return

        def worker():
            while self._running:
                try:
                    conn, _ = self.server_sock.accept()
                except socket.timeout:
                    continue
                except Exception:
                    break
                try:
                    conn.settimeout(1)
                    data = conn.recv(1024).decode("utf-8", errors="ignore").strip()
                    parts = data.split()
                    if len(parts) >= 2 and parts[0].upper() in ("BMP", "SHOW_BMP"):
                        self.root.after(0, self.show_bmp, data.split(maxsplit=1)[1].strip())
                    elif parts and parts[0].upper() in ("COLOR", "PURE"):
                        self.root.after(0, self.show_pure_color)
                    elif len(parts) >= 3 and all(p.lstrip("-").isdigit() for p in parts[:3]):
                        self.root.after(0, self.set_rgb, *map(int, parts[:3]))
                    elif len(parts) == 2 and parts[0].upper() == "GRAY" and parts[1].lstrip("-").isdigit():
                        self.root.after(0, self.set_grayscale, int(parts[1]))
                    elif len(parts) == 1 and parts[0].isdigit():
                        self.root.after(0, self.set_grayscale, int(parts[0]))
                    elif data.upper() == "PANEL_ON":
                        self.root.after(0, self.show_panel)
                    elif data.upper() == "PANEL_OFF":
                        self.root.after(0, self.hide_panel)
                    elif data.upper() == "QUIT":
                        self.root.after(0, self.on_close)
                    else:
                        conn.sendall(b"ERR\n")
                        continue
                    conn.sendall(b"OK\n")
                except Exception:
                    pass
                finally:
                    try: conn.close()
                    except Exception: pass

        threading.Thread(target=worker, daemon=True).start()


def try_send(msg, host="127.0.0.1", port=DEFAULT_PORT):
    try:
        with socket.create_connection((host, port), timeout=0.5) as s:
            s.sendall((msg + "\n").encode())
            return b"OK" in s.recv(1024)
    except Exception:
        return False


if __name__ == "__main__":
    init_r = init_g = init_b = 0
    has_args = False
    hide_panel = False
    bmp_target = None

    args = sys.argv[1:]
    if args and args[0] in ("--bmp", "-bmp", "-B", "-b") and len(args) > 1:
        bmp_target, has_args = args[1], True
    elif args and args[0].lower().endswith(".bmp") and not args[0].startswith("-"):
        bmp_target, has_args = args[0], True
    elif len(args) >= 3 and all(x.lstrip("-").isdigit() for x in args[:3]):
        init_r, init_g, init_b = map(int, args[:3]); has_args = True
    elif len(args) == 1 and args[0].isdigit():
        init_r = init_g = init_b = int(args[0]); has_args = True

    if "--hide-panel" in args:
        hide_panel = True

    if bmp_target and try_send(f"BMP {bmp_target}"):
        sys.exit(0)
    if has_args and not bmp_target and try_send(f"{init_r} {init_g} {init_b}"):
        sys.exit(0)
    if has_args and not hide_panel:
        hide_panel = True

    root = tk.Tk()
    app = RGBFullscreenApp(root, init_r, init_g, init_b, hide_panel)
    app.start_ipc_server()
    if bmp_target:
        root.after(80, lambda: app.show_bmp(bmp_target))
    root.mainloop()
