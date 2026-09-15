#ifndef CDMC_FILTER_H
#define CDMC_FILTER_H

#include <iostream>
#include <cudaEGL.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

using namespace std;

void init_process(const char *config_path);
void deinit_process();
void gpucal_process(CUeglFrame eglFrame, void ** usrptr);
void set_cdmc_enable(bool enable);
bool get_cdmc_enable();

#endif