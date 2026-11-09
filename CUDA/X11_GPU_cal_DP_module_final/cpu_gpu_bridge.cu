#include "cpu_gpu_bridge.h"
#include "gpu_cal.cuh"
#include "modules.cuh"
#include <gpiod.h>
#include <memory>
#include <atomic>
#include <thread>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <string>

static std::unique_ptr<DgModule> dg_module;
static std::unique_ptr<CdmcModule> cdmc_module;
static std::unique_ptr<DmcModule> dmc_module;

static ConfigData g_config;
static struct gpiod_chip *gpio_chip = NULL;
static struct gpiod_line *cdmc_swi = NULL;
static struct gpiod_line *dmc_swi = NULL;

static const char* FIFO_PATH = "/tmp/cdmc_cmd";
static std::atomic<bool> g_do_cdmc{false};
static std::atomic<bool> g_fifo_running{false};
static std::thread g_fifo_thread;

void set_cdmc_enable(bool enable) {
    g_do_cdmc.store(enable);
    cout << "[CDMC] 軟體切換狀態: " << (enable ? "開啟 (ON)" : "關閉 (OFF)") << endl;
}

bool get_cdmc_enable() {
    return g_do_cdmc.load();
}

static void cdmc_fifo_listener() {
    unlink(FIFO_PATH);
    if (mkfifo(FIFO_PATH, 0666) != 0 && errno != EEXIST) {
        cerr << "[CDMC FIFO] 建立 FIFO 失敗: " << strerror(errno) << endl;
        return;
    }
    chmod(FIFO_PATH, 0666);

    // 使用 O_RDWR 模式開啟 FIFO，即使外部寫入端關閉，read() 也不會遇到 EOF，可持續等待下一次寫入
    int fd = open(FIFO_PATH, O_RDWR);
    if (fd < 0) {
        cerr << "[CDMC FIFO] 開啟 FIFO 失敗: " << strerror(errno) << endl;
        return;
    }

    cout << "[CDMC FIFO] 監聽執行緒已啟動: " << FIFO_PATH << endl;

    char buf[256];
    std::string accumulator;

    while (g_fifo_running.load()) {
        int n = read(fd, buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            accumulator += buf;
            size_t pos;
            while ((pos = accumulator.find('\n')) != std::string::npos) {
                std::string line = accumulator.substr(0, pos);
                accumulator.erase(0, pos + 1);

                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                    line.pop_back();
                }
                while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
                    line.erase(line.begin());
                }

                if (line == "quit") {
                    break;
                }
                if (line == "cmd=1" || line == "1" || line.find("cmd=1") != std::string::npos) {
                    set_cdmc_enable(true);
                } else if (line == "cmd=0" || line == "0" || line.find("cmd=0") != std::string::npos) {
                    set_cdmc_enable(false);
                } else if (!line.empty()) {
                    cout << "[CDMC FIFO] 未知指令: " << line << endl;
                }
            }
        } else if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
    }

    close(fd);
    unlink(FIFO_PATH);
    cout << "[CDMC FIFO] 監聽執行緒結束。" << endl;
}

void printFirstThree(const char* label, unsigned char* d_ptr) {
    unsigned char h_data[4]; // 在 Stack 準備 3 個位元組的空間
    
    // 將前 3 個元素從 Device 拷貝回 Host
    cudaError_t err = cudaMemcpy(h_data, d_ptr+480, 4 * sizeof(unsigned char), cudaMemcpyDeviceToHost);
    
    if (err == cudaSuccess) {
        printf("[%s] First 4 elements:%2d %2d %2d %2d\n", 
               label, h_data[0], h_data[1], h_data[2], h_data[3]);
    } else {
        printf("[%s] CUDA Copy Failed: %s\n", label, cudaGetErrorString(err));
    }
}


void init_process(const char *config_path) {
    if (parse_config_csv(config_path, &g_config) != 0) {
        cout << "解析設定檔失敗"<< endl;
        return;
    }
    init_gpu_demura_levels((int*)g_config.demura_levels);

    // 初始化 GPIO
    gpio_chip = gpiod_chip_open_by_name("gpiochip0");
    if (gpio_chip) {
        cdmc_swi = gpiod_chip_get_line(gpio_chip, 144);
        dmc_swi = gpiod_chip_get_line(gpio_chip, 85);
        if (cdmc_swi) gpiod_line_request_input(cdmc_swi, "cdmc_switch"); 
        if (dmc_swi) gpiod_line_request_input(dmc_swi, "dmc_switch"); 
    }

    // 根據 Config 狀態動態分配與初始化 GPU 模組
    if (g_config.enable_dg) {
        dg_module = std::make_unique<DgModule>();
        if(dg_module->init(g_config)){
            cout << "DG 模組初始化完成"<< endl;
        }
        else {
            cout << "[Error] DG 模組初始化異常!"<< endl;
            dg_module.reset();
        }
    }

    if (g_config.enable_cdmc) {
        cdmc_module = std::make_unique<CdmcModule>();
        if(cdmc_module->init(g_config)){
            cout << "CDMC 模組初始化完成"<< endl;
        }
        else {
            cout << "[Error] CDMC 模組初始化異常!"<< endl;
            cdmc_module.reset();
        }
    } 
    if (g_config.enable_dmc) {
        dmc_module = std::make_unique<DmcModule>();
        if(dmc_module->init(g_config)){
            cout << "DMC 模組初始化完成"<< endl;
        }
        else {
            cout << "[Error] DMC 模組初始化異常!"<< endl;
            dmc_module.reset();
        }
    }

    // 啟動 CDMC FIFO 監聽執行緒 (/tmp/cdmc_cmd)
    g_fifo_running.store(true);
    g_fifo_thread = std::thread(cdmc_fifo_listener);
}

void gpucal_process(CUeglFrame eglFrame, void **usrptr) {
    int pitch = eglFrame.pitch; 
    unsigned char* d_frame = (unsigned char*)eglFrame.frame.pPitch[0];

    // 讀取 GPIO 即時狀態
    // bool do_dmc = (dmc_swi && gpiod_line_get_value(dmc_swi) > 0);
    // bool do_cdmc = (cdmc_swi && gpiod_line_get_value(cdmc_swi) > 0);
    bool do_dmc = 0;
    bool do_cdmc = 1;
    // bool do_cdmc = g_do_cdmc.load();

    // 模組化管線執行
    //dg_module->process(d_frame, pitch);
    
    if (do_cdmc) {
        if (g_config.enable_dg && dg_module) {
            dg_module->process(d_frame, pitch);
        }
        if (cdmc_module) {
            cdmc_module->process(d_frame, pitch); 
        }
    }
    else if(do_dmc){
    	if (g_config.enable_dg && dg_module) {
            dg_module->process(d_frame, pitch);
        }
        if (dmc_module) {
            dmc_module->process(d_frame, pitch);
        }
    }
    // 優化: main.cpp 緊接著呼叫 cudaDeviceSynchronize()，此處省略多餘全域同步以減少 Context 切換開銷
    // cuCtxSynchronize();
}

void deinit_process() {
    // 停止 FIFO 監聽執行緒
    if (g_fifo_running.load()) {
        g_fifo_running.store(false);
        int fd = open(FIFO_PATH, O_WRONLY | O_NONBLOCK);
        if (fd >= 0) {
            const char* quit_cmd = "quit\n";
            ssize_t ret = write(fd, quit_cmd, strlen(quit_cmd));
            (void)ret;
            close(fd);
        }
        if (g_fifo_thread.joinable()) {
            g_fifo_thread.join();
        }
    }

    if (cdmc_swi) gpiod_line_release(cdmc_swi); 
    if (dmc_swi) gpiod_line_release(dmc_swi); 
    if (gpio_chip) gpiod_chip_close(gpio_chip);

    // 獨佔指標銷毀時會自動呼叫解構子，這裡手動調用 deinit 清理 VRAM
    if (dg_module) dg_module->deinit();
    if (cdmc_module) cdmc_module->deinit();
    if (dmc_module) dmc_module->deinit();
}
