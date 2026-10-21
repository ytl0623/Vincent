#ifndef CDMC_GPU_CUH
#define CDMC_GPU_CUH

#include <cuda_runtime.h>
#include <stdint.h>
#include "config.h"

//--Demura RGB idx
#define REF_R 0
#define REF_G 1
#define REF_B 2

//--input frame RGBA idx
#define FRAME_R 0  
#define FRAME_G 1
#define FRAME_B 2
#define FRAME_A 3

void init_gpu_demura_levels(int* host_levels);
__global__ void cdmc_cal(unsigned char *d_R, unsigned char *d_G, unsigned char *d_B, unsigned char *in_frame, int pitch, int w, int h);
__global__ void dmc_cal(unsigned char *d_W, unsigned char *in_frame, int pitch, int w, int h);
__global__ void dg_cal(int *DG, unsigned char *in_frame, int pitch, int w, int h);
__global__ void dg_cal_dual(const int *DG_L, const int *DG_R, unsigned char *in_frame, int pitch, int w, int h, int split_x);

enum RotationMode {
    ROTATION_NONE = 0,
    ROTATION_CW_90 = 1,
    ROTATION_CW_180 = 2,
    ROTATION_CW_270 = 3
};

cudaError_t cuda_rotate_crop_rgba(
    const unsigned char *d_src, int src_pitch,
    int src_x_offset, int src_y_offset,
    int slice_w, int slice_h,
    unsigned char *d_dst, int dst_pitch,
    int dst_w, int dst_h,
    RotationMode rot_mode);

#endif
