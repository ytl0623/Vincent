#ifndef BMP_READER_H
#define BMP_READER_H

#include <dirent.h>

int get_next_file(DIR *dir, char *filename, int max_len);
int read_bmp(const char *filename, unsigned char *bmp_data, int panel_w, int panel_h);

#endif