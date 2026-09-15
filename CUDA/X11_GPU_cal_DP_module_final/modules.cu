#include "modules.cuh"
#include "gpu_cal.cuh" // 存放你原本的 __global__ kernel 宣告
#include "bmp_reader.h"
#include <cstdio>
#include <cstdlib>

// --- IFilterModule ---
void IFilterModule::calcGridBlock(const void* kernelFunc) {
    blockSize = 256;
    int minGridSize = 0;
    cudaError_t err = cudaOccupancyMaxPotentialBlockSize(&minGridSize, &blockSize, kernelFunc, 0, 0);
    if (err != cudaSuccess || blockSize <= 0) {
        blockSize = 256;
        cudaGetLastError(); // 清除可能產生的錯誤碼 (如 cudaErrorInvalidDeviceFunction)
    }
    if (panel_w > 0 && panel_h > 0 && blockSize > 0) {
        gridSize = ((panel_w * panel_h) + blockSize - 1) / blockSize;
    } else {
        gridSize = 1;
    }
    printf("[IFilterModule] panel: %dx%d, blockSize: %d, gridSize: %d\n", panel_w, panel_h, blockSize, gridSize);
}

// --- DgModule ---
bool DgModule::init(const ConfigData& config) {
    panel_w = config.panel_width;
    panel_h = config.panel_height;
    
    int *h_DG = (int*)malloc(sizeof(int) * DEMURA_COLORS * DG_MAX_LEVELS);
    if (parse_DG_csv(config.dg_csv_path, h_DG) != 0) {
        printf("DG file error!\n");
        free(h_DG);
        return false;
    }

    size_t size = DEMURA_COLORS * DG_MAX_LEVELS * sizeof(int);
    cudaMalloc(&d_DG, size);
    cudaMemcpy(d_DG, h_DG, size, cudaMemcpyHostToDevice);
    free(h_DG);

    // 預先計算並設定 Grid/Block
    calcGridBlock((const void*)dg_cal);
    return true;
}

void DgModule::process(unsigned char* d_in_frame, int pitch) {
    if (gridSize <= 0 || blockSize <= 0) {
        fprintf(stderr, "[DG] 錯誤: 無效的 Grid/Block 配置 (grid=%d, block=%d)\n", gridSize, blockSize);
        return;
    }
    dg_cal<<<gridSize, blockSize>>>(d_DG, d_in_frame, pitch, panel_w, panel_h);
    cudaError_t err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "[DG] Kernel 啟動失敗: %s\n", cudaGetErrorString(err));
    }
}

void DgModule::deinit() {
    if (d_DG) cudaFree(d_DG);
}

// --- CdmcModule ---
bool CdmcModule::init(const ConfigData& config) {
    panel_w = config.panel_width;
    panel_h = config.panel_height;

    size_t ref_size = panel_w * panel_h * DEMURA_COLORS * DEMURA_LEVELS * sizeof(unsigned char);
    cudaMalloc(&d_ref_R, ref_size);
    cudaMalloc(&d_ref_G, ref_size);
    cudaMalloc(&d_ref_B, ref_size);

    unsigned char *h_ref_R = (unsigned char *)malloc(ref_size);
    unsigned char *h_ref_G = (unsigned char *)malloc(ref_size);
    unsigned char *h_ref_B = (unsigned char *)malloc(ref_size);

    char filename[MAX_STR_LEN];
    for (int i = 0; i < DEMURA_COLORS; i++) {
        long memidx = 0;
        for (int j = 0; j < DEMURA_LEVELS; j++) {
            snprintf(filename, MAX_STR_LEN, "%s/%s%d%s", config.demura_bmp_folder_path, config.demura_file_name_header[i], config.demura_levels[j], config.file_ext);
            char header = config.demura_file_name_header[i][0];

            int ret = 0;
            if (header == 'r' || header == 'R') {
                ret = read_bmp(filename, h_ref_R + memidx, panel_w, panel_h);
            } else if (header == 'g' || header == 'G') {
                ret = read_bmp(filename, h_ref_G + memidx, panel_w, panel_h);
            } else if (header == 'b' || header == 'B') {
                ret = read_bmp(filename, h_ref_B + memidx, panel_w, panel_h);
            } else {
                printf("CDMC file header error!\n");
                free(h_ref_R); free(h_ref_G); free(h_ref_B);
                return false;
            }
            if (ret != 0) {
                printf("CDMC read_bmp failed: %s\n", filename);
                free(h_ref_R); free(h_ref_G); free(h_ref_B);
                return false;
            }
            memidx += (panel_w * panel_h * DEMURA_COLORS * sizeof(unsigned char));
        }
    }

    cudaMemcpy(d_ref_R, h_ref_R, ref_size, cudaMemcpyHostToDevice);
    cudaMemcpy(d_ref_G, h_ref_G, ref_size, cudaMemcpyHostToDevice);
    cudaMemcpy(d_ref_B, h_ref_B, ref_size, cudaMemcpyHostToDevice);

    free(h_ref_R); free(h_ref_G); free(h_ref_B);

    calcGridBlock((const void*)cdmc_cal);
    return true;
}

void CdmcModule::process(unsigned char* d_in_frame, int pitch) {
    if (gridSize <= 0 || blockSize <= 0) {
        fprintf(stderr, "[CDMC] 錯誤: 無效的 Grid/Block 配置 (grid=%d, block=%d)\n", gridSize, blockSize);
        return;
    }
    cdmc_cal<<<gridSize, blockSize>>>(d_ref_R, d_ref_G, d_ref_B, d_in_frame, pitch, panel_w, panel_h);
    cudaError_t err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "[CDMC] Kernel 啟動失敗: %s\n", cudaGetErrorString(err));
    }
}

void CdmcModule::deinit() {
    if (d_ref_R) cudaFree(d_ref_R);
    if (d_ref_G) cudaFree(d_ref_G);
    if (d_ref_B) cudaFree(d_ref_B);
}

// --- DmcModule (W/Grey 實作邏輯同上，僅載入單通道參考圖) ---
bool DmcModule::init(const ConfigData& config) {
    panel_w = config.panel_width;
    panel_h = config.panel_height;

    size_t ref_size = panel_w * panel_h * DEMURA_COLORS * DEMURA_LEVELS * sizeof(unsigned char);
    cudaMalloc(&d_ref_W, ref_size);
    unsigned char *h_ref_W = (unsigned char *)malloc(ref_size);

    long memidx = 0;
    char filename[MAX_STR_LEN];
    for (int j = 0; j < DEMURA_LEVELS; j++) {
            snprintf(filename, MAX_STR_LEN, "%s/%s%d%s", config.demura_bmp_folder_path, config.demura_file_name_header[DEMURA_COLORS], config.demura_levels[j], config.file_ext);

            if (strstr(filename,"Grey") != NULL || strstr(filename,"grey") != NULL ) {
                read_bmp(filename, h_ref_W + memidx, panel_w, panel_h);
            } else {
                printf("DMC file header error!\n");
                free(h_ref_W);
                return false;
            }

            memidx += (panel_w * panel_h * DEMURA_COLORS * sizeof(unsigned char));
        }

    cudaMemcpy(d_ref_W, h_ref_W, ref_size, cudaMemcpyHostToDevice);

    free(h_ref_W);

    calcGridBlock((const void*)dmc_cal);
    return true;
}

void DmcModule::process(unsigned char* d_in_frame, int pitch) {
    if (gridSize <= 0 || blockSize <= 0) {
        fprintf(stderr, "[DMC] 錯誤: 無效的 Grid/Block 配置 (grid=%d, block=%d)\n", gridSize, blockSize);
        return;
    }
    dmc_cal<<<gridSize, blockSize>>>(d_ref_W, d_in_frame, pitch, panel_w, panel_h);
    cudaError_t err = cudaGetLastError();
    if (err != cudaSuccess) {
        fprintf(stderr, "[DMC] Kernel 啟動失敗: %s\n", cudaGetErrorString(err));
    }
}

void DmcModule::deinit() {
    if (d_ref_W) cudaFree(d_ref_W);
}