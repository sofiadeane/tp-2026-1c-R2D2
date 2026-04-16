#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <commons/log.h>
#include <netdb.h>
#include <unistd.h>
#include <commons/config.h>
#include<commons/collections/list.h>
#include<string.h>
#include<assert.h>
#include <pthread.h>

extern t_log* logger;

int iniciar_servidor(char* puerto);
int esperar_conexion(int socket_servidor);
int crear_conexion(char *ip, char* puerto);
void liberar_conexion(int socket_cliente);
//t_log* iniciar_logger(void);
