#ifndef KERNEL_H
#define KERNEL_H


#include <utils/hello.h>
#include <utils/utils.h>

void obtener_config();
void verificar_conexion(int socket);
void aceptar_conexiones(int socket_servidor);
void* manejar_cliente(void*args);

#endif


