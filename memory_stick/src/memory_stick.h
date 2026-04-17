#ifndef MEMORY_STICK_H
#define MEMORY_STICK_H

#include <stdio.h>
#include <stdlib.h>
#include <commons/log.h>
#include <commons/string.h>
#include <commons/config.h>

#include "utils_client.h"
#include "utils_server.h"

void obtener_config();
t_log* iniciar_logger(void);
void terminar_programa(int conexion, t_log* logger, t_config* config);
void* manejar_cliente(void* args);
void aceptar_conexiones(int socket_servidor);

#endif
