#ifndef KERNEL_H
#define KERNEL_H


#include <utils/hello.h>
#include <utils/utils.h>

typedef enum {
    NEW,
    READY,
    EXEC,
    BLOCK,
    SUSP_READY,
    SUSP_BLOCK,
    EXIT
} t_estado;

typedef struct {
    uint32_t pid;
    t_estado estado;
    int prioridad;
    // falta agregar cosas
} t_pcb;

void obtener_config();
void verificar_conexion(int socket);
void aceptar_conexiones(int socket_servidor);


#endif


