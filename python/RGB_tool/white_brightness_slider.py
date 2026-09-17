import tkinter as tk

SPECIAL_GRAYS = [24, 32, 64, 96, 128, 192, 224]
PRESET_GRAYS = [0, 24, 32, 64, 96, 128, 192, 224, 255]

PANEL = "#1b1f27"
CARD = "#242933"
TEXT = "#f4f6f8"
MUTED = "#9ca5b1"
BORDER = "#343b47"
ACCENT = "#d9dde3"
WHITE = "#ffffff"



class MarkedSlider(tk.Frame):
    def __init__(self, parent, from_=0, to=255, special_values=None,
                 command=None, bg=CARD, accent_color="#d9dde3", snap_dist=3):
        super().__init__(parent, bg=bg)
        self.from_, self.to = from_, to
        self.special_values = special_values or SPECIAL_GRAYS
        self.command, self.accent_color = command, accent_color
        self.snap_dist = snap_dist
        self._val = 0
        self._internal = False

        self.slider = tk.Scale(
            self, from_=from_, to=to, orient=tk.HORIZONTAL,
            bg=bg, fg=MUTED, troughcolor="#3a414d",
            activebackground=accent_color, highlightthickness=0,
            bd=0, showvalue=False, sliderlength=18, width=12,
            relief=tk.FLAT, command=self._on_scale)
        self.slider.pack(fill=tk.X)

        self.canvas = tk.Canvas(self, height=25, bg=bg, highlightthickness=0)
        self.canvas.pack(fill=tk.X)
        self.canvas.bind("<Configure>", lambda e: self.draw_ticks())
        self.canvas.bind("<Button-1>", self._on_canvas_click)
        self.canvas.bind("<Motion>", self._on_motion)
        self.canvas.bind("<Leave>", lambda e: self.canvas.config(cursor=""))

    def _snap(self, v):
        near = [x for x in self.special_values if abs(v-x) <= self.snap_dist]
        return min(near, key=lambda x: abs(v-x)) if near else v

    def _on_scale(self, value):
        if self._internal: return
        v = self._snap(int(float(value)))
        if v != int(float(value)):
            self._internal = True; self.slider.set(v); self._internal = False
        self._val = v
        self.draw_ticks()
        if self.command: self.command(v)

    def _on_canvas_click(self, event):
        try:
            choices = [(abs(event.x-self.slider.coords(v)[0]), v)
                       for v in self.special_values if self.slider.coords(v)]
            if choices and min(choices)[0] <= 18:
                self.set(min(choices)[1]); return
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
        if self.slider.winfo_width() <= 1: return
        a, b = self.slider.coords(self.from_), self.slider.coords(self.to)
        if not a or not b: return
        self.canvas.create_line(a[0], 3, b[0], 3, fill=BORDER)
        for i, v in enumerate(self.special_values):
            c = self.slider.coords(v)
            if not c: continue
            x, active = c[0], self._val == v
            y2, ty = (8, 15) if i % 2 == 0 else (16, 23)
            color = "#ffffff" if active else MUTED
            self.canvas.create_line(x, 3, x, y2, fill=color, width=2 if active else 1)
            self.canvas.create_text(x, ty, text=str(v), fill=color,
                                    font=("TkDefaultFont", 8, "bold" if active else "normal"))

    def get(self): return self._val

    def set(self, value):
        self._val = max(self.from_, min(self.to, int(value)))
        self._internal = True; self.slider.set(self._val); self._internal = False
        self.draw_ticks()
        if self.command: self.command(self._val)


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


class FullScreenApp:

    def __init__(self, root):
        self.root = root
        self.root.title("白光灰階亮度檢視器")
        self.root.attributes("-fullscreen", True)
        self.root.configure(bg="#ffffff")
        self.root.bind("<Escape>", lambda e: self.on_close())
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)
        self.root.bind("<F11>", self.toggle_fullscreen)
        self.root.bind("<Control_L>", self.toggle_panel)
        self.root.bind("<Control_R>", self.toggle_panel)
        self.root.bind("<Prior>", lambda e: self.step_special_gray(-1))
        self.root.bind("<Next>", lambda e: self.step_special_gray(1))
        self.root.bind("<bracketleft>", lambda e: self.step_special_gray(-1))
        self.root.bind("<bracketright>", lambda e: self.step_special_gray(1))

        self.root.bind("<Button-1>", self.on_bg_click)
        self.root.bind("<Double-Button-1>", self.on_bg_click)
        self.root.bind("<Button-3>", self.on_bg_right_click)

        self._updating = False
        self.is_panel_visible = True
        self.panel_x, self.panel_y = 54, 54
        self.panel_w, self.panel_h = 500, 285
        self.val_var = tk.StringVar(value="255")

        self._build_panel()
        self.slider.set(255)
        self.highlight_presets(255)
        self.update_color(255)

    def _button(self, parent, text, command):
        return tk.Button(parent, text=text, command=command, bg="#2b313c", fg=TEXT,
                          activebackground="#424a57", activeforeground=TEXT,
                          relief=tk.FLAT, bd=0, cursor="hand2",
                          font=("TkDefaultFont", 9, "bold"), padx=7, pady=5)

    def _build_panel(self):
        self.control_frame = tk.Frame(self.root, bg=PANEL,
                                      highlightbackground=BORDER, highlightthickness=1)
        self.control_frame.place(x=self.panel_x, y=self.panel_y,
                                 width=self.panel_w, height=self.panel_h)

        header = tk.Frame(self.control_frame, bg="#20252e", height=52)
        header.pack(fill=tk.X); header.pack_propagate(False)
        title = tk.Label(header, text="WHITE / GRAY  CONTROL", bg="#20252e", fg=TEXT,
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

        hint = tk.Label(header, text="點擊螢幕/Ctrl：顯示面版", bg="#20252e", fg=MUTED,
                        font=("TkDefaultFont", 8))
        hint.pack(side=tk.RIGHT, padx=(0, 10))
        for w in (header, title, hint):
            w.bind("<ButtonPress-1>", self.on_drag_start)
            w.bind("<B1-Motion>", self.on_drag_motion)

        body = tk.Frame(self.control_frame, bg=PANEL, padx=16, pady=14)
        body.pack(fill=tk.BOTH, expand=True)

        self.preview = tk.Frame(body, bg="#ffffff", height=48,
                                highlightbackground=BORDER, highlightthickness=1)
        self.preview.pack(fill=tk.X, pady=(0, 10)); self.preview.pack_propagate(False)
        self.preview_text = tk.Label(self.preview, bg="#ffffff", fg="#111318",
                                     font=("Consolas", 13, "bold"))
        self.preview_text.pack(expand=True)

        row = tk.Frame(body, bg=CARD, padx=10, pady=7)
        row.pack(fill=tk.X, pady=2)
        tk.Label(row, text="Y", bg=CARD, fg=TEXT, width=2,
                 font=("TkDefaultFont", 10, "bold")).pack(side=tk.LEFT)

        self.slider = MarkedSlider(row, special_values=SPECIAL_GRAYS, bg=CARD,
                                   command=self.on_slider_change)
        self.slider.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=8)

        self.entry = tk.Entry(row, textvariable=self.val_var, width=4,
                              bg="#171a20", fg=TEXT, insertbackground=TEXT,
                              relief=tk.FLAT, justify="center",
                              font=("Consolas", 10, "bold"))
        self.entry.pack(side=tk.RIGHT, ipady=4)
        self.entry.bind("<Return>", lambda e: self.normalize_entry())
        self.entry.bind("<FocusOut>", lambda e: self.normalize_entry())

        tk.Label(body, text="灰階快捷", bg=PANEL, fg=MUTED,
                 font=("TkDefaultFont", 9, "bold")).pack(anchor="w", pady=(8, 5))
        grid = tk.Frame(body, bg=PANEL); grid.pack(fill=tk.X)
        self.preset_buttons = {}
        for v in PRESET_GRAYS:
            b = self._button(grid, str(v), lambda x=v: self.set_brightness(x))
            b.pack(side=tk.LEFT, expand=True, fill=tk.X, padx=2)
            self.preset_buttons[v] = b

        self.info_label = tk.Label(body, text="", bg=PANEL, fg=MUTED,
                                   font=("Consolas", 9), anchor="w")
        self.info_label.pack(fill=tk.X, pady=(8, 0))

    def on_drag_start(self, event):
        self.drag_start_x, self.drag_start_y = event.x, event.y

    def on_drag_motion(self, event):
        x = self.control_frame.winfo_x()-self.drag_start_x+event.x
        y = self.control_frame.winfo_y()-self.drag_start_y+event.y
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

    def on_close(self):
        self.root.destroy()

    def toggle_fullscreen(self, event=None):
        self.root.attributes("-fullscreen", not self.root.attributes("-fullscreen"))

    def on_slider_change(self, val):
        if self._updating: return
        self._updating = True
        self.val_var.set(str(int(val)))
        self._updating = False
        self.update_color(int(val))
        self.highlight_presets(int(val))

    def on_entry_change(self, *args):
        if self._updating: return
        try:
            v = max(0, min(255, int(self.val_var.get().strip())))
        except ValueError:
            return
        self.set_brightness(v)

    def normalize_entry(self):
        self.val_var.set(str(self.slider.get()))

    def set_brightness(self, v):
        v = max(0, min(255, int(v)))
        self._updating = True
        self.val_var.set(str(v))
        self.slider.set(v)
        self._updating = False
        self.update_color(v)
        self.highlight_presets(v)

    def step_special_gray(self, direction):
        cur = self.slider.get()
        candidates = [v for v in PRESET_GRAYS if v > cur] if direction > 0 else [v for v in PRESET_GRAYS if v < cur]
        if candidates:
            target = candidates[0] if direction > 0 else candidates[-1]
        else:
            target = PRESET_GRAYS[0] if direction > 0 else PRESET_GRAYS[-1]
        self.set_brightness(target)

    def highlight_presets(self, current):
        for v, b in self.preset_buttons.items():
            if v == current:
                b.config(bg="#697382", fg="#ffffff", relief=tk.SUNKEN)
            else:
                b.config(bg="#2b313c", fg=TEXT, relief=tk.FLAT)

    def update_color(self, v):
        color = f"#{v:02X}{v:02X}{v:02X}"
        self.root.configure(bg=color)
        fg = "#111318" if v > 175 else "#ffffff"
        self.preview.configure(bg=color)
        self.preview_text.configure(bg=color, fg=fg, text=color)
        pct = round(v / 255 * 100, 1)
        tag = "  • 特殊灰階" if v in SPECIAL_GRAYS else ""
        self.info_label.config(text=f"亮度  {v:3d} / 255    {pct:5.1f}%    |    HEX  {color}{tag}")


if __name__ == "__main__":
    root = tk.Tk()
    app = FullScreenApp(root)
    root.mainloop()
