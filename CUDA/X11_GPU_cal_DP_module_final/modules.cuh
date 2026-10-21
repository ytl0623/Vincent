#ifndef FILTER_MODULES_CUH
#define FILTER_MODULES_CUH

#include <cuda_runtime.h>
#include "config.h"

// 基礎模組介面
class IFilterModule {
protected:
    int panel_w;
    int panel_h;
    int blockSize;
    int gridSize;

    // 輔助函數：計算 Kernel 的最佳 Block/Grid 大小
    void calcGridBlock(const void* kernelFunc);

public:
    virtual ~IFilterModule() = default;
    virtual bool init(const ConfigData& config) = 0;
    virtual void process(unsigned char* d_in_frame, int pitch) = 0;
    virtual void deinit() = 0;
};

// DG 模組
class DgModule : public IFilterModule {
private:
    int* d_DG;     // Panel 0 (Left) 或單片共用
    int* d_DG_R;   // Panel 1 (Right)
    bool is_dual;  // 是否為雙片獨立 DG
    int split_x;   // 雙片分界 X 座標 (預設 panel_w / 2)
public:
    DgModule();
    ~DgModule();
    bool init(const ConfigData& config) override;
    void process(unsigned char* d_in_frame, int pitch) override;
    void deinit() override;
};

// CDMC 模組 (RGB)
class CdmcModule : public IFilterModule {
private:
    unsigned char *d_ref_R, *d_ref_G, *d_ref_B;
public:
    bool init(const ConfigData& config) override;
    void process(unsigned char* d_in_frame, int pitch) override;
    void deinit() override;
};

// DMC 模組 (White/Grey)
class DmcModule : public IFilterModule {
private:
    unsigned char *d_ref_W;
public:
    bool init(const ConfigData& config) override;
    void process(unsigned char* d_in_frame, int pitch) override;
    void deinit() override;
};

#endif
