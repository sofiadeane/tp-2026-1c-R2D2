#ifndef CPU_H_
#define CPU_H_


#include <utils/hello.h>
#include <utils/utils.h>


extern char* ip_kscheduler;
extern char* puerto_kscheduler;
extern int socket_kscheduler;


extern char* ip_kmemory;
extern char* puerto_kmemory;
extern int socket_kmemory;


extern char* ip_memorystick;
extern char* puerto_memorystick;
extern int socket_memorystick;


extern int cpu_id;


void obtener_config();


#endif