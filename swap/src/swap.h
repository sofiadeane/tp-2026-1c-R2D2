#ifndef SWAP_H_
#define SWAP_H_

#include <utils/hello.h>
#include <utils/utils.h>

extern char* swap_file_path;
extern int swap_file_size;
extern int block_size;
extern int fd_swap;

void obtener_config(char* config_path);
void inicializar_archivo_swap();


#endif