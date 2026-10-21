#ifndef CONFIG_H
#define CONFIG_H

#define MAX_STR_LEN 256
#define DEMURA_LEVELS 7
#define DEMURA_COLORS 3
#define DG_MAX_LEVELS 1024
#define MAX_DG_PATHS 2

typedef struct {
    int panel_width;
    int panel_height; // 修正拼字
    int demura_levels[DEMURA_LEVELS];
    int level_count;
    
    char demura_bmp_folder_path[MAX_STR_LEN];
    char demura_file_name_header[DEMURA_COLORS+1][MAX_STR_LEN];
    int header_count;

    char input_bmp_folder_path[MAX_STR_LEN]; 
    char output_bmp_folder_path[MAX_STR_LEN];
    char file_ext[MAX_STR_LEN];
    
    char dg_csv_path[MAX_DG_PATHS][MAX_STR_LEN]; // 新增：支援單片 (1 個) 或雙片 (2 個, [0]=Left, [1]=Right)
    int dg_count;                                 // 實際解析之 DG 路徑數量

    // 功能啟動標記 (由解析函數自動判斷)
    bool enable_cdmc; // 如果 header 包含 r, g, b
    bool enable_dmc;  // 如果 header 包含 w 或 grey
    bool enable_dg;   // 如果 dg_csv_path 有值
} ConfigData;

int parse_config_csv(const char *filepath, ConfigData *config);
int parse_DG_csv(const char *filepath, int *DG);

#endif
