#include "cpu_gpu_bridge.h"
#include "gpu_cal.cuh"
#include "modules.cuh"
#include <gpiod.h>
#include <memory>

static std::unique_ptr<DgModule> dg_module;
static std::unique_ptr<CdmcModule> cdmc_module;
static std::unique_ptr<DmcModule> dmc_module;

static ConfigData g_config;
static struct gpiod_chip *gpio_chip = NULL;
static struct gpiod_line *cdmc_swi = NULL;
static struct gpiod_line *dmc_swi = NULL;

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
        }
    }

    if (g_config.enable_cdmc) {
        cdmc_module = std::make_unique<CdmcModule>();
        if(cdmc_module->init(g_config)){
            cout << "CDMC 模組初始化完成"<< endl;
        }
        else {
            cout << "[Error] CDMC 模組初始化異常!"<< endl;
        }
    } 
    if (g_config.enable_dmc) {
        dmc_module = std::make_unique<DmcModule>();
        if(dmc_module->init(g_config)){
            cout << "DMC 模組初始化完成"<< endl;
        }
        else {
            cout << "[Error] DMC 模組初始化異常!"<< endl;
        }
    }
}

void gpucal_process(CUeglFrame eglFrame, void **usrptr) {
    int pitch = eglFrame.pitch; 
    unsigned char* d_frame = (unsigned char*)eglFrame.frame.pPitch[0];

    // 讀取 GPIO 即時狀態
    // bool do_dmc = (dmc_swi && gpiod_line_get_value(dmc_swi) > 0);
    bool do_cdmc = (cdmc_swi && gpiod_line_get_value(cdmc_swi) > 0);
	bool do_dmc = 0;	
    // bool do_cdmc = 1;

    // 模組化管線執行
    //dg_module->process(d_frame, pitch);
    
    if (do_cdmc) {
        if (g_config.enable_dg) {
            dg_module->process(d_frame, pitch);
        }
        cdmc_module->process(d_frame, pitch); 
    }
    else if(do_dmc){
    	if (g_config.enable_dg) {
            dg_module->process(d_frame, pitch);
        }
        dmc_module->process(d_frame, pitch);
    }
    cuCtxSynchronize();
}

void deinit_process() {
    if (cdmc_swi) gpiod_line_release(cdmc_swi); 
    if (dmc_swi) gpiod_line_release(dmc_swi); 
    if (gpio_chip) gpiod_chip_close(gpio_chip);

    // 獨佔指標銷毀時會自動呼叫解構子，這裡手動調用 deinit 清理 VRAM
    if (dg_module) dg_module->deinit();
    if (cdmc_module) cdmc_module->deinit();
    if (dmc_module) dmc_module->deinit();
}
