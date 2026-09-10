#ifndef CDMC_GPU_CUH
#define CDMC_GPU_CUH

#include <cuda_runtime.h>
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

#endif