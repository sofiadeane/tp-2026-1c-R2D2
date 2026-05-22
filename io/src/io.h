#ifndef IO_H
#define IO_H

#include <utils/hello.h>
#include <utils/utils.h>
#include <commons/string.h>

extern char* ip_kernel;
extern char* puerto_kernel;
extern int socket_ksch;

void obtener_config(char* path_config);

#endif