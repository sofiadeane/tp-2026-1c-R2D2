#ifndef MEMORY_STICK_H
#define MEMORY_STICK_H

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>
#include <commons/log.h>
#include <commons/config.h>

#include <utils/utils.h>

// Buffer de datos físicos
extern uint8_t* memoria;
extern int tamanio_memoria;
extern pthread_mutex_t mutex_memoria;
extern int socket_kernel_memory;
extern int memory_delay; // ms que demora cada acceso (MEMORY_DELAY)

void obtener_config(char* config_path);
t_log* iniciar_logger(void);
void terminar_programa(int conexion, t_log* logger, t_config* config);

// Hilo que atiende las ops que llegan desde KM (LEER/ESCRIBIR)
void* manejar_operaciones_km(void* arg);

// Loop que acepta conexiones de CPUs
void servidor_cpus(int socket_servidor);

#endif
